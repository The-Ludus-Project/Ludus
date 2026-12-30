// Tests for the best-effort glTF 2.0 / GLB importer (gltf-best-effort-v1).
// Checked-in fixtures live in fixtures/gltf (see fixtures/generate_scene_fixtures.py);
// malformed, unsupported and limit cases are generated in memory.

#include "import_test_support.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/runtime/resources/scene.h>

#include "importers/gltf/gltf_reader.h"
#include "importers/transform_utilities.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace
{
using namespace ludus::scene_import_tests;
using namespace ludus::content::scene_cook;
using namespace ludus::content::scene_cook::importers;
using ludus::content::Status;
using ludus::foundation::core::float32;
using ludus::foundation::core::float64;
using ludus::foundation::core::uint32;
using ludus::foundation::core::usize;

/// A two-texel red and black image for checking cooked texture bindings.
constexpr std::string_view RED_BLACK_IMAGE =
    R"({"uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAEUlEQVR4nGP4z8Dwn4GB4T8ADfsC/qkyT+AAAAAASUVORK5CYII="})";

Status ReadGltf(std::string_view bytes,
                SceneIr& outScene,
                DiagnosticLog& outLog,
                std::span<const MemorySourceFile> files = {},
                const Cancellation* cancelOrNull = nullptr)
{
    MemorySourceResolver resolver(files);
    return gltf::ReadScene(AsBytes(bytes), "memory.gltf", resolver, outScene, outLog, cancelOrNull);
}

bool HasCode(const DiagnosticLog& log, std::string_view code)
{
    return log.CountOccurrences(code) != 0;
}

bool HasSkippedPrimitiveMessage(const DiagnosticLog& log, std::string_view text)
{
    for (const Diagnostic& diagnostic : log.GetEntries())
    {
        if (diagnostic.Code.GetView() == codes::PRIMITIVE_SKIPPED &&
            diagnostic.Message.GetView().find(text) != std::string_view::npos)
        {
            return true;
        }
    }
    return false;
}

/// Occurrences recorded for exactly this code, warning severity and message.
uint32 CountMessages(const DiagnosticLog& log, std::string_view code, std::string_view message)
{
    for (const Diagnostic& diagnostic : log.GetEntries())
    {
        if (diagnostic.Code.GetView() == code && diagnostic.Severity == DiagnosticSeverity::Warning &&
            diagnostic.Message.GetView() == message)
        {
            return diagnostic.Count;
        }
    }
    return 0;
}

/// A minimal valid asset: one triangle from a base64 buffer, with optional extra
/// top-level members and replacement mesh/accessor JSON.
std::string
MakeTriangle(std::string_view extra = {}, std::string_view accessorExtra = {}, std::string_view primitiveExtra = {})
{
    // Three float32 positions: (0,0,0) (1,0,0) (0,1,0).
    const std::string buffer = "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA";
    return std::string(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)") +
           R"("meshes":[{"primitives":[{"attributes":{"POSITION":0})" + std::string(primitiveExtra) + "}]}]," +
           R"("buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,)" + buffer + R"("}],)" +
           R"("bufferViews":[{"buffer":0,"byteLength":36}],)" +
           R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3")" + std::string(accessorExtra) +
           "}]" + std::string(extra) + "}";
}

bool CancelImmediately(void*) noexcept
{
    return true;
}

float64 GetDeterminant(const ludus::foundation::math::Matrix4d& matrix)
{
    return ComputeLinearDeterminant(matrix);
}
} // namespace

TEST_CASE("glTF import explains skipped points and lines without changing triangle geometry", "[scene_cook][gltf]")
{
    constexpr std::string_view REPAIR = "create mesh faces";
    ScratchDirectory scratch;
    const std::string entry = scratch.GetPath("points.gltf");
    WriteFile(entry, MakeTriangle({}, {}, R"(,"mode":0)"));
    for (const bool isDryRun : {true, false})
    {
        CAPTURE(isDryRun);
        BestEffortOptions options;
        options.IsDryRun = isDryRun;
        BestEffortResult result;
        CookError error;
        REQUIRE(ImportGltfBestEffort(entry, options, result, error) == false);
        CHECK(error.Message.View().find("export a mesh with triangle faces") != std::string_view::npos);
        CHECK(result.Bundle.IsEmpty() == true);
        REQUIRE(result.Report.IsEmpty() == false);
        const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
        CHECK(report.find(codes::PRIMITIVE_SKIPPED) != std::string_view::npos);
        CHECK(report.find(REPAIR) != std::string_view::npos);
    }

    SceneIr mixed;
    DiagnosticLog log;
    REQUIRE(ReadGltf(MakeTriangle({}, {}, R"(},{"attributes":{"POSITION":0},"mode":3)"), mixed, log) == Status::Ok);
    CHECK(mixed.Shapes.GetSize() == 1);
    REQUIRE(log.CountOccurrences(codes::PRIMITIVE_SKIPPED) == 1);
    CHECK(HasSkippedPrimitiveMessage(log, REPAIR) == true);

    SceneIr unknown;
    DiagnosticLog unknownLog;
    CHECK(ReadGltf(MakeTriangle({}, {}, R"(,"mode":7)"), unknown, unknownLog) == Status::Invalid);
    REQUIRE(unknownLog.CountOccurrences(codes::PRIMITIVE_SKIPPED) == 1);
    CHECK(HasSkippedPrimitiveMessage(unknownLog, "unknown primitive mode") == true);

    WriteFile(entry, MakeTriangle());
    BestEffortResult repaired;
    CookError repairError;
    REQUIRE(ImportGltfBestEffort(entry, {}, repaired, repairError) == true);
    CHECK(repaired.Bundle.IsEmpty() == false);
}

TEST_CASE("Explicit glTF environment retains latitude longitude HDR energy and provenance",
          "[scene_cook][gltf][environment]")
{
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("scene.gltf"), MakeTriangle());
    // PFM rows are bottom-up. Distinct poles and longitudes catch accidental PBRT
    // equal-area reprojection, orientation changes and display tone mapping.
    constexpr usize SAMPLE_COUNT = 12;
    const ludus::foundation::StaticArray<float32, SAMPLE_COUNT> samples{{2, 3, 4, 5, 6, 7, 125952, 16, 32, 8, 9, 10}};
    std::string image = "PF\n2 2\n-1\n";
    image.append(reinterpret_cast<const char*>(samples.GetData()), samples.GetSize() * sizeof(samples[0]));
    WriteFile(scratch.GetPath("sky.pfm"), image);
    BestEffortOptions options;
    options.EnvironmentFile = "sky.pfm";
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), options, result, error) == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Environment.Width == 2);
    REQUIRE(decoded.Environment.Height == 2);
    REQUIRE(decoded.Environment.Pixels.GetSize() == 4);
    CHECK(decoded.Environment.Rgb == math::Vector3{16, 16, 16});
    CHECK(decoded.Environment.Pixels[0] * decoded.Environment.Rgb.X == math::Vector3{125952, 16, 32});
    CHECK(decoded.Environment.Pixels[1] * decoded.Environment.Rgb.X == math::Vector3{8, 9, 10});
    CHECK(decoded.Environment.Pixels[2] * decoded.Environment.Rgb.X == math::Vector3{2, 3, 4});
    bool hasEnvironmentInput = false;
    for (const ludus::foundation::String& input : result.Inputs)
    {
        hasEnvironmentInput |= input.GetView() == "sky.pfm";
    }
    CHECK(hasEnvironmentInput == true);
    const ludus::content::Digest expected = ludus::content::Hash(AsBytes(image));
    for (usize i = 0; i < result.Inputs.GetSize(); ++i)
    {
        if (result.Inputs[i].GetView() == "sky.pfm")
        {
            CHECK(result.InputDigests[i] == expected);
        }
    }
    options.IsDryRun = true;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), options, result, error) == true);
    CHECK(result.Bundle.IsEmpty() == true);
    CHECK(result.Inputs.GetSize() == 2);
    CHECK(result.InputDigests[1] == expected);
    options.EnvironmentFile = "../outside.pfm";
    CHECK(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), options, result, error) == false);
    options.EnvironmentFile = "missing.pfm";
    CHECK(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), options, result, error) == false);
}

TEST_CASE("The glTF anisotropy scalar profile survives cooking and reports textured fallback",
          "[scene_cook][gltf][anisotropy]")
{
    namespace format = ludus::content::scene_format;
    // One triangle with +Z normals and authored, mirrored +X tangents.
    const std::string_view source = R"({
        "asset":{"version":"2.0"},
        "extensionsUsed":["KHR_materials_anisotropy"],
        "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
        "meshes":[{"primitives":[
            {"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2},"material":0},
            {"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2},"material":1},
            {"attributes":{"POSITION":0,"NORMAL":1},"material":2}
        ]}],
        "buffers":[{"byteLength":120,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AACAPwAAAAAAAAAAAACAvwAAgD8AAAAAAAAAAAAAgL8AAIA/AAAAAAAAAAAAAIC/"}],
        "bufferViews":[
            {"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},
            {"buffer":0,"byteOffset":72,"byteLength":48}
        ],
        "accessors":[
            {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
            {"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
            {"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"}
        ],
        "materials":[
            {"name":"Scalar brush","pbrMetallicRoughness":{"roughnessFactor":0.5},"extensions":{
                "KHR_materials_anisotropy":{"anisotropyStrength":0.5,"anisotropyRotation":-0.4}}},
            {"name":"Textured brush","extensions":{
                "KHR_materials_anisotropy":{"anisotropyStrength":0.5,"anisotropyTexture":{"index":0}}}},
            {"name":"Missing tangent","extensions":{
                "KHR_materials_anisotropy":{"anisotropyStrength":0.5}}}
        ]
    })";
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("brush.gltf"), source);
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("brush.gltf"), {}, result, error) == true);
    const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
    INFO(report);
    CHECK(report.find("opaque pure metal with constant strength") != std::string_view::npos);
    CHECK(report.find("Re-export with authored normals and tangents") != std::string_view::npos);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 3);
    CHECK(decoded.Materials[0].Scattering.Model == format::MaterialModel::AnisotropicMetal);
    CHECK(decoded.Materials[0].Scattering.AlphaU == 0.4375F);
    CHECK(decoded.Materials[0].Scattering.AlphaV == 0.25F);
    CHECK(decoded.Materials[0].Scattering.CoatingThickness == static_cast<float32>(-0.4 / math::kTau));
    CHECK(decoded.Materials[0].Metallic == 1);
    CHECK(decoded.Materials[1].Scattering.Model == format::MaterialModel::MetallicRoughness);
    CHECK(decoded.Materials[2].Scattering.Model == format::MaterialModel::MetallicRoughness);
}

TEST_CASE("A normal-mapped glTF brush cooks as directional metal with its map and authored tangents",
          "[scene_cook][gltf][anisotropy]")
{
    namespace format = ludus::content::scene_format;
    // The triangle, +Z normals and mirrored +X tangents of the scalar profile test, with a strided view of the
    // positions as texture coordinates.
    const std::string_view source = R"({
        "asset":{"version":"2.0"},
        "extensionsUsed":["KHR_materials_anisotropy"],
        "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
        "meshes":[{"primitives":[
            {"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2,"TEXCOORD_0":3},"material":0},
            {"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2,"TEXCOORD_0":3},"material":1}
        ]}],
        "buffers":[{"byteLength":120,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AACAPwAAAAAAAAAAAACAvwAAgD8AAAAAAAAAAAAAgL8AAIA/AAAAAAAAAAAAAIC/"}],
        "bufferViews":[
            {"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},
            {"buffer":0,"byteOffset":72,"byteLength":48},{"buffer":0,"byteLength":36,"byteStride":12}
        ],
        "accessors":[
            {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
            {"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
            {"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"},
            {"bufferView":3,"componentType":5126,"count":3,"type":"VEC2"}
        ],
        "images":[{"uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAIAAAB7QOjdAAAAD0lEQVR42mNYFXqnoeE/AAybA9sBlZoHAAAAAElFTkSuQmCC"}],
        "textures":[{"source":0}],
        "materials":[
            {"name":"Mapped brush","normalTexture":{"index":0},"pbrMetallicRoughness":{"roughnessFactor":0.5},
             "extensions":{"KHR_materials_anisotropy":{"anisotropyStrength":0.5}}},
            {"name":"Flat brush","pbrMetallicRoughness":{"roughnessFactor":0.5},
             "extensions":{"KHR_materials_anisotropy":{"anisotropyStrength":0.5}}}
        ]
    })";
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("mapped.gltf"), source);
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("mapped.gltf"), {}, result, error) == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 2);
    for (const ludus::resources::SceneMaterial& material : decoded.Materials)
    {
        CHECK(material.Scattering.Model == format::MaterialModel::AnisotropicMetal);
        CHECK(material.Scattering.AlphaU == 0.4375F);
        CHECK(material.Scattering.AlphaV == 0.25F);
    }
    const ludus::resources::SceneMaterial& mapped = decoded.Materials[0];
    REQUIRE(mapped.SurfaceTexture != format::NO_TEXTURE);
    CHECK(mapped.NormalScale == 1);
    const ludus::resources::SceneTexture& surface = decoded.Textures[mapped.SurfaceTexture];
    CHECK(surface.IsLinear == true);
    CHECK(surface.Pixels[0] == 170);
    CHECK(surface.Pixels[1] == 85);
    CHECK(decoded.Materials[1].SurfaceTexture == format::NO_TEXTURE);
    for (const ludus::resources::SceneMesh& mesh : decoded.Meshes)
    {
        REQUIRE(mesh.Tangents.GetSize() == mesh.Positions.GetSize());
        for (const math::Vector4& tangent : mesh.Tangents)
        {
            CHECK(tangent == math::Vector4{1, 0, 0, -1});
        }
    }
}

TEST_CASE("glTF lights of zero intensity are kept disabled and reported", "[scene_cook][gltf][lights]")
{
    // Like the Intel Sponza glTF: a sun whose exporter wrote intensity 0, pointing down its -Z.
    std::string withLights =
        MakeTriangle(R"(,"extensionsUsed":["KHR_lights_punctual"],"extensions":{"KHR_lights_punctual":{"lights":[)"
                     R"({"type":"directional","intensity":0},{"type":"point","intensity":0}]}})");
    const std::string nodes = R"("nodes":[{"mesh":0}],)";
    const usize at = withLights.find(nodes);
    REQUIRE(at != std::string::npos);
    withLights.replace(at,
                       nodes.size(),
                       R"("nodes":[{"mesh":0},{"rotation":[-0.7071068,0,0,0.7071068],)"
                       R"("extensions":{"KHR_lights_punctual":{"light":0}}},)"
                       R"({"extensions":{"KHR_lights_punctual":{"light":1}}}],)");
    const std::string roots = R"("nodes":[0])";
    const usize rootsAt = withLights.find(roots);
    REQUIRE(rootsAt != std::string::npos);
    withLights.replace(rootsAt, roots.size(), R"("nodes":[0,1,2])");
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("scene.gltf"), withLights);
    BestEffortOptions options;
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), options, result, error) == true);
    std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
    INFO(report);
    // One folded warning counts both lights and names the remedies, since nothing else lights the scene.
    CHECK(report.find("\"code\": \"LIGHT_DISABLED\"") != std::string_view::npos);
    CHECK(report.find("no enabled light or environment, so choose an environment or add a World light") !=
          std::string_view::npos);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Lights.GetSize() == 2);
    // The disabled sun keeps its authored direction for an editor repair to follow.
    const ludus::resources::SceneLight& sun = decoded.Lights[0];
    CHECK(sun.Kind == ludus::resources::SceneLightKind::Directional);
    CHECK(sun.IsEnabled == false);
    CHECK(std::abs(sun.DirectionWorld.Y + 1) < 1e-5F);

    // With a chosen environment the scene is lit, and the warning only reports the lights.
    constexpr usize SAMPLE_COUNT = 12;
    const ludus::foundation::StaticArray<float32, SAMPLE_COUNT> samples{{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}};
    std::string image = "PF\n2 2\n-1\n";
    image.append(reinterpret_cast<const char*>(samples.GetData()), samples.GetSize() * sizeof(samples[0]));
    WriteFile(scratch.GetPath("sky.pfm"), image);
    options.EnvironmentFile = "sky.pfm";
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), options, result, error) == true);
    report = std::string_view(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
    CHECK(report.find("\"code\": \"LIGHT_DISABLED\"") != std::string_view::npos);
    CHECK(report.find("choose an environment") == std::string_view::npos);
}

TEST_CASE("glTF base colour factors apply once to sampled and constant textures", "[scene_cook][gltf]")
{
    ScratchDirectory scratch;
    const std::string material = R"(,"materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.25,0.5,0.75,1])";
    const std::string image = R"(,"textures":[{"source":0}],"images":[)" + std::string(RED_BLACK_IMAGE) + "]";
    for (const bool hasTexture : {false, true})
    {
        const std::string extra = material + (hasTexture == true ? R"(,"baseColorTexture":{"index":0})" : "") + "}}]" +
                                  (hasTexture == true ? image : "");
        WriteFile(scratch.GetPath("scene.gltf"), MakeTriangle(extra, {}, ",\"material\":0"));
        BestEffortResult result;
        CookError error;
        REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), {}, result, error) == true);
        ludus::resources::SceneDefinition decoded;
        REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
                ludus::resources::Status::Ok);
        REQUIRE(decoded.Materials.GetSize() == 1);
        const ludus::resources::SceneMaterial& cooked = decoded.Materials[0];
        CHECK(cooked.HasSourceMaterial == true);
        const ludus::resources::SceneTexture& texture = decoded.Textures[cooked.Texture];
        if (hasTexture == true)
        {
            CHECK(cooked.Reflectance == ludus::foundation::math::Vector3{.25F, .5F, .75F});
            CHECK(texture.Pixels[0] == 255); // Red source remains untinted sRGB, not multiplied twice.
            CHECK(texture.Pixels[1] == 0);
            CHECK(texture.Pixels[2] == 0);
        }
        else
        {
            CHECK(cooked.Reflectance == ludus::foundation::math::Vector3{1, 1, 1});
            CHECK(texture.Pixels[0] == 137); // The constant's linear factor is already in its sRGB swatch.
            CHECK(texture.Pixels[1] == 188);
            CHECK(texture.Pixels[2] == 225);
        }
    }
}

namespace
{
constexpr usize UV_AXES = 2;
constexpr uint32 GL_REPEAT = 10497;
constexpr uint32 GL_CLAMP_TO_EDGE = 33071;
constexpr uint32 GL_MIRRORED_REPEAT = 33648;

/// Red, green / blue, white: every texel differs, so a missing or misplaced reflection changes a sample.
constexpr std::string_view QUADRANT_IMAGE =
    R"({"uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEklEQVR4nGP4z8DwHwyBNBgAAEnICff5q7YNAAAAAElFTkSuQmCC"})";
constexpr uint32 QUADRANT_EXTENT = 2;
/// Colors by row, then column.
constexpr ludus::foundation::StaticArray<ludus::foundation::StaticArray<uint32, QUADRANT_EXTENT>, QUADRANT_EXTENT>
    QUADRANT_RGB{{{{0xff0000, 0x00ff00}}, {{0x0000ff, 0xffffff}}}};
/// Three positions, then UVs (-1,-1) (2,-1) (-1,2): one and a half reflected cells around the origin.
constexpr std::string_view WIDE_UV_BUFFER =
    "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAACAvwAAgL8AAABAAACAvwAAgL8AAABA";
/// The same positions with UVs (0,0) (1,0) (0,1), inside one tile.
constexpr std::string_view UNIT_UV_BUFFER =
    "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/";

/// One textured triangle per material; `buffers[i]` holds its positions and UVs.
std::string MakeTexturedTriangles(std::span<const std::string_view> buffers, std::string_view textureMembers)
{
    std::string primitives;
    std::string data;
    std::string views;
    std::string accessors;
    for (usize i = 0; i < buffers.size(); ++i)
    {
        const std::string separator = i == 0 ? "" : ",";
        const std::string position = std::to_string(i * 2);
        const std::string texcoord = std::to_string(i * 2 + 1);
        const std::string buffer = std::to_string(i);
        primitives.append(separator).append(R"({"attributes":{"POSITION":)").append(position);
        primitives.append(R"(,"TEXCOORD_0":)").append(texcoord).append(R"(},"material":)").append(buffer).append("}");
        data.append(separator).append(R"({"byteLength":60,"uri":"data:application/octet-stream;base64,)");
        data.append(buffers[i]).append(R"("})");
        views.append(separator).append(R"({"buffer":)").append(buffer).append(R"(,"byteLength":36},{"buffer":)");
        views.append(buffer).append(R"(,"byteOffset":36,"byteLength":24})");
        accessors.append(separator).append(R"({"bufferView":)").append(position);
        accessors.append(R"(,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":)").append(texcoord);
        accessors.append(R"(,"componentType":5126,"count":3,"type":"VEC2"})");
    }
    return R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
           R"("meshes":[{"primitives":[)" +
           primitives + R"(]}],"buffers":[)" + data + R"(],"bufferViews":[)" + views + R"(],"accessors":[)" +
           accessors + R"(],"images":[)" + std::string(QUADRANT_IMAGE) + "]," + std::string(textureMembers) + "}";
}

std::string MakeSampler(uint32 wrapS, uint32 wrapT)
{
    return R"({"wrapS":)" + std::to_string(wrapS) + R"(,"wrapT":)" + std::to_string(wrapT) + "}";
}

/// Texels and wrap mode along one texture axis.
struct WrappedAxis final
{
    uint32 Extent = 0;
    uint32 Mode = GL_REPEAT;
};

/// Texel that nearest sampling selects, written from the glTF 2.0 / OpenGL wrap definitions rather than the importer.
uint32 WrapTexel(float64 coordinate, const WrappedAxis& axis)
{
    const float64 tile = std::floor(coordinate);
    float64 fraction = coordinate - tile;
    if (axis.Mode == GL_MIRRORED_REPEAT && std::fmod(std::fabs(tile), 2.0) == 1.0)
    {
        fraction = 1.0 - fraction;
    }
    return static_cast<uint32>(fraction * axis.Extent);
}

/// Authored KHR_texture_transform values; the default changes nothing.
struct AuthoredTransform final
{
    math::Vector2d Offset{};
    float64 Rotation = 0;
    math::Vector2d Scale{1, 1};
};

/// The extension's steps one at a time: scale, turn counter-clockwise as seen with v pointing down, then move.
math::Vector2d TransformAuthored(math::Vector2d uv, const AuthoredTransform& transform)
{
    const math::Vector2d scaled{uv.X * transform.Scale.X, uv.Y * transform.Scale.Y};
    const float64 cosine = std::cos(transform.Rotation);
    const float64 sine = std::sin(transform.Rotation);
    return math::Vector2d{scaled.X * cosine + scaled.Y * sine, scaled.Y * cosine - scaled.X * sine} + transform.Offset;
}

std::string MakeTransform(const AuthoredTransform& transform)
{
    return R"("extensions":{"KHR_texture_transform":{"offset":[)" + std::to_string(transform.Offset.X) + "," +
           std::to_string(transform.Offset.Y) + R"(],"rotation":)" + std::to_string(transform.Rotation) +
           R"(,"scale":[)" + std::to_string(transform.Scale.X) + "," + std::to_string(transform.Scale.Y) + "]}}";
}

/// Whether a coordinate is too close to a texel border for float32 and authored coordinates to agree on the texel.
bool IsNearTexelBorder(float64 coordinate)
{
    constexpr float64 MARGIN = 1.0e-4; // Texels; the cooked coordinates carry float32 rounding.
    const float64 texel = coordinate * QUADRANT_EXTENT;
    return std::fabs(texel - std::round(texel)) < MARGIN;
}

/// Compare a cooked triangle with the authored sampler on a grid of points, away from texel borders.
void CheckAuthoredSampling(const ludus::resources::SceneMesh& mesh,
                           const ludus::resources::SceneTexture& texture,
                           uint32 wrapS,
                           uint32 wrapT,
                           const AuthoredTransform& transform = {})
{
    constexpr uint32 STEPS = 24;
    constexpr float64 OFFSET = 0.3; // Not a multiple of a half texel, so no sample sits on a border.
    constexpr float64 UV_ORIGIN = -1.0;
    constexpr float64 UV_SPAN = 3.0;
    REQUIRE(mesh.Texcoords.GetSize() == 3);
    uint32 compared = 0;
    uint32 skipped = 0;
    for (uint32 j = 0; j < STEPS; ++j)
    {
        for (uint32 i = 0; i + j + 1 < STEPS; ++i)
        {
            const float64 s = (i + OFFSET) / STEPS;
            const float64 t = (j + OFFSET) / STEPS;
            const math::Vector2d authored =
                TransformAuthored({UV_ORIGIN + UV_SPAN * s, UV_ORIGIN + UV_SPAN * t}, transform);
            if (IsNearTexelBorder(authored.X) == true || IsNearTexelBorder(authored.Y) == true)
            {
                ++skipped;
                continue;
            }
            // Object position (s, t) carries authored UV (-1 + 3s, -1 + 3t); interpolate the cooked UV there.
            ludus::foundation::StaticArray<float64, UV_AXES> cooked{};
            for (usize corner = 0; corner < 3; ++corner)
            {
                const ludus::foundation::math::Vector3& position = mesh.Positions[corner];
                const float64 weight = position.X > 0.5F ? s : position.Y > 0.5F ? t : 1.0 - s - t;
                cooked[0] += weight * static_cast<float64>(mesh.Texcoords[corner].X);
                cooked[1] += weight * static_cast<float64>(mesh.Texcoords[corner].Y);
            }
            const uint32 x = WrapTexel(cooked[0], { .Extent = texture.Width });
            const uint32 y = WrapTexel(cooked[1], { .Extent = texture.Height });
            const usize texel = (usize{y} * texture.Width + x) * ludus::content::scene_format::TEXEL_BYTES;
            const uint32 actual = uint32{texture.Pixels[texel]} << 16 | uint32{texture.Pixels[texel + 1]} << 8 |
                                  uint32{texture.Pixels[texel + 2]};
            const uint32 column = WrapTexel(authored.X, { .Extent = QUADRANT_EXTENT, .Mode = wrapS });
            const uint32 row = WrapTexel(authored.Y, { .Extent = QUADRANT_EXTENT, .Mode = wrapT });
            CAPTURE(s, t, x, y, column, row);
            REQUIRE(actual == QUADRANT_RGB[row][column]);
            ++compared;
        }
    }
    CHECK(compared + skipped == STEPS * (STEPS - 1) / 2);
    CHECK(skipped < compared / 10); // ludus-style: magic-number the grid must stay mostly away from borders
}

void ImportTextured(const std::string& document, ludus::resources::SceneDefinition& outScene, std::string& outReport)
{
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("scene.gltf"), document);
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), {}, result, error) == true);
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), outScene) ==
            ludus::resources::Status::Ok);
    outReport.assign(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
}
} // namespace

TEST_CASE("glTF mirrored-repeat samplers keep their reflection on each axis", "[scene_cook][gltf][mirrored]")
{
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{WIDE_UV_BUFFER}};
    for (const uint32 wrapS : {GL_REPEAT, GL_MIRRORED_REPEAT})
    {
        for (const uint32 wrapT : {GL_REPEAT, GL_MIRRORED_REPEAT})
        {
            CAPTURE(wrapS, wrapT);
            ludus::resources::SceneDefinition scene;
            std::string report;
            ImportTextured(
                MakeTexturedTriangles(
                    buffers,
                    R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"emissiveFactor":[1,1,1],)"
                    R"("emissiveTexture":{"index":1}}],"textures":[{"source":0,"sampler":0},{"source":0}],"samplers":[)" +
                        MakeSampler(wrapS, wrapT) + "]"),
                scene,
                report);
            REQUIRE(scene.Meshes.GetSize() == 1);
            REQUIRE(scene.Materials.GetSize() == 1);
            const ludus::resources::SceneMaterial& material = scene.Materials[0];
            const ludus::resources::SceneTexture& base = scene.Textures[material.Texture];
            CHECK(base.Width == (wrapS == GL_MIRRORED_REPEAT ? 2 : 1) * QUADRANT_EXTENT);
            CHECK(base.Height == (wrapT == GL_MIRRORED_REPEAT ? 2 : 1) * QUADRANT_EXTENT);
            CheckAuthoredSampling(scene.Meshes[0], base, wrapS, wrapT);
            // A plain repeating map of the same material shares the halved coordinates.
            REQUIRE(material.EmissionTexture != ludus::content::scene_format::NO_TEXTURE);
            CheckAuthoredSampling(scene.Meshes[0], scene.Textures[material.EmissionTexture], GL_REPEAT, GL_REPEAT);
            CHECK(report.find(codes::TEXTURE_APPROXIMATED) == std::string::npos);
        }
    }
}

TEST_CASE("glTF mirrored cells are baked only for materials whose coordinates leave the tile",
          "[scene_cook][gltf][mirrored]")
{
    const ludus::foundation::StaticArray<std::string_view, 2> buffers{{WIDE_UV_BUFFER, UNIT_UV_BUFFER}};
    ludus::resources::SceneDefinition scene;
    std::string report;
    ImportTextured(MakeTexturedTriangles(
                       buffers,
                       R"("materials":[{"name":"Wide","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},)"
                       R"({"name":"Unit","pbrMetallicRoughness":{"metallicFactor":0,"baseColorTexture":{"index":0}}}],)"
                       R"("textures":[{"source":0,"sampler":0}],"samplers":[)" +
                           MakeSampler(GL_MIRRORED_REPEAT, GL_MIRRORED_REPEAT) + "]"),
                   scene,
                   report);
    REQUIRE(scene.Objects.GetSize() == 2);
    REQUIRE(scene.Materials.GetSize() == 2);
    for (const ludus::resources::SceneObject& object : scene.Objects)
    {
        const ludus::resources::SceneMaterial& material = scene.Materials[object.Material];
        const ludus::resources::SceneTexture& texture = scene.Textures[material.Texture];
        const bool isWide = material.Metallic == 1.0F;
        CAPTURE(isWide);
        CHECK(texture.Width == (isWide == true ? 2 : 1) * QUADRANT_EXTENT);
        if (isWide == true)
        {
            CheckAuthoredSampling(scene.Meshes[object.Mesh], texture, GL_MIRRORED_REPEAT, GL_MIRRORED_REPEAT);
        }
        else
        {
            float32 largest = 0;
            for (const ludus::foundation::math::Vector2& texcoord : scene.Meshes[object.Mesh].Texcoords)
            {
                largest = std::fmax(largest, texcoord.X);
            }
            CHECK(largest == 1.0F); // The unit material's coordinates are not halved.
        }
    }
    CHECK(report.find(codes::TEXTURE_APPROXIMATED) == std::string::npos);
}

TEST_CASE("glTF mirrored wrapping beside a clamped map is reported with its material", "[scene_cook][gltf][mirrored]")
{
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{WIDE_UV_BUFFER}};
    ludus::resources::SceneDefinition scene;
    std::string report;
    ImportTextured(MakeTexturedTriangles(
                       buffers,
                       R"("materials":[{"name":"Tiled wall","pbrMetallicRoughness":{"baseColorTexture":{"index":0}},)"
                       R"("emissiveFactor":[1,1,1],"emissiveTexture":{"index":1}}],)"
                       R"("textures":[{"source":0,"sampler":0},{"source":0,"sampler":1}],"samplers":[)" +
                           MakeSampler(GL_MIRRORED_REPEAT, GL_MIRRORED_REPEAT) + "," +
                           MakeSampler(GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE) + "]"),
                   scene,
                   report);
    CHECK(scene.Textures[scene.Materials[0].Texture].Width == QUADRANT_EXTENT);
    CHECK(report.find(codes::TEXTURE_APPROXIMATED) != std::string::npos);
    CHECK(report.find("Tiled wall") != std::string::npos);
    CHECK(report.find("another texture of the material clamps") != std::string::npos);
}

TEST_CASE("A KHR_texture_transform shared by a material's maps is baked before mirrored cells",
          "[scene_cook][gltf][texture_transform]")
{
    constexpr float64 QUARTER_TURN = math::kPi / 2;
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{WIDE_UV_BUFFER}};
    const AuthoredTransform transforms[] = {
        { .Offset = {0.3, -0.2} },
        { .Scale = {4, 2.5} },
        { .Rotation = 0.4 },
        { .Rotation = QUARTER_TURN },
        { .Offset = {0, 1}, .Scale = {1, -1} },
        { .Offset = {0.15, 0.35}, .Rotation = -0.7, .Scale = {3, 1.5} },
    };
    for (const AuthoredTransform& transform : transforms)
    {
        const std::string extension = MakeTransform(transform);
        for (const uint32 wrap : {GL_REPEAT, GL_MIRRORED_REPEAT})
        {
            CAPTURE(extension, wrap);
            ludus::resources::SceneDefinition scene;
            std::string report;
            // The occlusion map is not stored, so its missing transform does not matter.
            std::string document = R"("extensionsUsed":["KHR_texture_transform"],)"
                                   R"("extensionsRequired":["KHR_texture_transform"],)"
                                   R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,)";
            document += extension;
            document += R"(}},"emissiveFactor":[1,1,1],"emissiveTexture":{"index":1,)";
            document += extension;
            document += R"(},"occlusionTexture":{"index":1}}],)"
                        R"("textures":[{"source":0,"sampler":0},{"source":0}],"samplers":[)";
            document += MakeSampler(wrap, wrap);
            document += ']';
            ImportTextured(MakeTexturedTriangles(buffers, document), scene, report);
            REQUIRE(scene.Meshes.GetSize() == 1);
            REQUIRE(scene.Materials.GetSize() == 1);
            const ludus::resources::SceneMaterial& material = scene.Materials[0];
            CheckAuthoredSampling(scene.Meshes[0], scene.Textures[material.Texture], wrap, wrap, transform);
            REQUIRE(material.EmissionTexture != ludus::content::scene_format::NO_TEXTURE);
            CheckAuthoredSampling(scene.Meshes[0],
                                  scene.Textures[material.EmissionTexture],
                                  GL_REPEAT,
                                  GL_REPEAT,
                                  transform);
            CHECK(report.find(codes::TEXTURE_APPROXIMATED) == std::string::npos);
            CHECK(report.find(codes::EXTENSION_IGNORED) == std::string::npos);
        }
    }
}

TEST_CASE("glTF mirrored cells are baked by the transformed coordinates", "[scene_cook][gltf][texture_transform]")
{
    struct Case final
    {
        std::string_view Buffer;
        AuthoredTransform Transform;
        uint32 Copies = 1;
    };
    const Case cases[] = {
        // Unit coordinates leave the tile once scaled, and wide ones fit inside it.
        { .Buffer = UNIT_UV_BUFFER, .Transform = { .Scale = {3, 3} }, .Copies = 2 },
        { .Buffer = WIDE_UV_BUFFER, .Transform = { .Offset = {0.5, 0.5}, .Scale = {0.25, 0.25} }, .Copies = 1 },
    };
    for (const Case& current : cases)
    {
        CAPTURE(current.Copies);
        const ludus::foundation::StaticArray<std::string_view, 1> buffers{{current.Buffer}};
        ludus::resources::SceneDefinition scene;
        std::string report;
        ImportTextured(MakeTexturedTriangles(buffers,
                                             R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,)" +
                                                 MakeTransform(current.Transform) +
                                                 R"(}}}],"textures":[{"source":0,"sampler":0}],"samplers":[)" +
                                                 MakeSampler(GL_MIRRORED_REPEAT, GL_MIRRORED_REPEAT) + "]"),
                       scene,
                       report);
        CHECK(scene.Textures[scene.Materials[0].Texture].Width == current.Copies * QUADRANT_EXTENT);
    }
}

TEST_CASE("The KHR_texture_transform rotation example selects the lower left quadrant",
          "[scene_cook][gltf][texture_transform]")
{
    // The extension's README describes this transform in words, which fixes the direction of rotation.
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{UNIT_UV_BUFFER}};
    ludus::resources::SceneDefinition scene;
    std::string report;
    ImportTextured(MakeTexturedTriangles(
                       buffers,
                       R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{)"
                       R"("KHR_texture_transform":{"offset":[0,1],"rotation":1.57079632679,"scale":[0.5,0.5]}}}}}],)"
                       R"("textures":[{"source":0}])"),
                   scene,
                   report);
    math::Vector2 sum{};
    for (const math::Vector2& texcoord : scene.Meshes[0].Texcoords)
    {
        CHECK(texcoord.X >= -1.0e-6F);
        CHECK(texcoord.X <= 0.500001F);
        CHECK(texcoord.Y >= 0.499999F);
        CHECK(texcoord.Y <= 1.000001F);
        sum = sum + texcoord;
    }
    CHECK(std::fabs(sum.X - 0.5F) < 1.0e-5F);
    CHECK(std::fabs(sum.Y - 2.5F) < 1.0e-5F);
}

TEST_CASE("Different KHR_texture_transform values follow the base color map and name the material",
          "[scene_cook][gltf][texture_transform]")
{
    const AuthoredTransform baseTransform{ .Offset = {0.25, 0}, .Scale = {3, 3} };
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{WIDE_UV_BUFFER}};
    ludus::resources::SceneDefinition scene;
    std::string report;
    ImportTextured(
        MakeTexturedTriangles(buffers,
                              R"("materials":[{"name":"Tiled wall","pbrMetallicRoughness":{"baseColorTexture":{)"
                              R"("index":0,)" +
                                  MakeTransform(baseTransform) +
                                  R"(}},"emissiveFactor":[1,1,1],"emissiveTexture":{"index":0}}],)"
                                  R"("textures":[{"source":0}])"),
        scene,
        report);
    CheckAuthoredSampling(scene.Meshes[0],
                          scene.Textures[scene.Materials[0].Texture],
                          GL_REPEAT,
                          GL_REPEAT,
                          baseTransform);
    INFO(report);
    CHECK(report.find(codes::TEXTURE_APPROXIMATED) != std::string::npos);
    CHECK(report.find("All follow the base color texture. Re-export with one transform for every texture. "
                      "Material: Tiled wall") != std::string::npos);
}

TEST_CASE("A KHR_texture_transform texCoord selects the imported set or falls back to the core mapping",
          "[scene_cook][gltf][texture_transform]")
{
    const AuthoredTransform scaled{ .Scale = {2, 2} };
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{WIDE_UV_BUFFER}};
    const auto importInfo =
        [&buffers](std::string_view info, ludus::resources::SceneDefinition& outScene, std::string& outReport) {
            ImportTextured(MakeTexturedTriangles(buffers,
                                                 R"("materials":[{"name":"Tiled wall","pbrMetallicRoughness":{)"
                                                 R"("baseColorTexture":{"index":0,)" +
                                                     std::string(info) + R"(}}}],"textures":[{"source":0}])"),
                           outScene,
                           outReport);
        };
    ludus::resources::SceneDefinition overridden;
    std::string report;
    importInfo(R"("texCoord":1,"extensions":{"KHR_texture_transform":{"texCoord":0,"scale":[2,2]}})",
               overridden,
               report);
    CheckAuthoredSampling(overridden.Meshes[0],
                          overridden.Textures[overridden.Materials[0].Texture],
                          GL_REPEAT,
                          GL_REPEAT,
                          scaled);
    CHECK(report.find(codes::TEXTURE_DROPPED) == std::string::npos);

    ludus::resources::SceneDefinition fallback;
    importInfo(R"("extensions":{"KHR_texture_transform":{"texCoord":1,"scale":[2,2]}})", fallback, report);
    CheckAuthoredSampling(fallback.Meshes[0], fallback.Textures[fallback.Materials[0].Texture], GL_REPEAT, GL_REPEAT);
    INFO(report);
    CHECK(report.find("uses TEXCOORD_0 untransformed") != std::string::npos);
    CHECK(report.find("Material: Tiled wall") != std::string::npos);
}

/// glTF of one triangle in the XY plane per material, given as JSON objects. Position (x, y) has texture
/// coordinates (x, y), a +Z normal and the authored tangent +X with a negative sign; texture 0 is QUADRANT_IMAGE.
std::string MakeTangentTriangles(std::string_view mapped, std::string_view flat)
{
    std::string source =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[
                {"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2,"TEXCOORD_0":3},"material":0},
                {"attributes":{"POSITION":0,"NORMAL":1,"TANGENT":2,"TEXCOORD_0":3},"material":1}]}],
            "buffers":[{"byteLength":120,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AACAPwAAAAAAAAAAAACAvwAAgD8AAAAAAAAAAAAAgL8AAIA/AAAAAAAAAAAAAIC/"}],
            "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},
                {"buffer":0,"byteOffset":72,"byteLength":48},{"buffer":0,"byteLength":36,"byteStride":12}],
            "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
                {"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
                {"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"},
                {"bufferView":3,"componentType":5126,"count":3,"type":"VEC2"}],
            "images":[)";
    source += QUADRANT_IMAGE;
    source += R"(],"textures":[{"source":0}],"materials":[)";
    source += mapped;
    source += ',';
    source += flat;
    source += "]}";
    return source;
}

TEST_CASE("A turned KHR_texture_transform turns the tangents of a normal map only",
          "[scene_cook][gltf][texture_transform]")
{
    struct Case final
    {
        std::string_view Transform;
        math::Vector4 Mapped;
        bool IsGenerated = false;
    };
    // Position (x, y) has texture coordinates (x, y) and the authored tangent +X with a negative sign.
    const Case cases[] = {
        { .Transform = R"("offset":[0.5,0],"scale":[2,3])", .Mapped = {1, 0, 0, -1} },
        // A quarter turn samples u along +Y; reflecting u points it along -X and changes the handedness.
        { .Transform = R"("rotation":1.5707963267948966)", .Mapped = {0, 1, 0, -1}, .IsGenerated = true },
        { .Transform = R"("offset":[1,0],"scale":[-1,1])", .Mapped = {-1, 0, 0, 1}, .IsGenerated = true },
        // A collapsed coordinate has no direction to follow.
        { .Transform = R"("scale":[0,1])", .Mapped = {1, 0, 0, -1} },
    };
    for (const Case& current : cases)
    {
        CAPTURE(current.Transform);
        const std::string info =
            R"({"index":0,"extensions":{"KHR_texture_transform":{)" + std::string(current.Transform) + "}}}";
        std::string mapped = R"({"normalTexture":)";
        mapped += info;
        mapped += '}';
        std::string flat = R"({"pbrMetallicRoughness":{"metallicFactor":0,"baseColorTexture":)";
        flat += info;
        flat += "}}";
        const std::string source = MakeTangentTriangles(mapped, flat);
        ludus::resources::SceneDefinition scene;
        std::string report;
        ImportTextured(source, scene, report);
        INFO(report);
        CHECK((report.find(codes::TANGENTS_GENERATED) != std::string::npos) == current.IsGenerated);
        REQUIRE(scene.Objects.GetSize() == 2);
        for (const ludus::resources::SceneObject& object : scene.Objects)
        {
            const bool isMapped =
                scene.Materials[object.Material].SurfaceTexture != ludus::content::scene_format::NO_TEXTURE;
            CAPTURE(isMapped);
            const math::Vector4 expected = isMapped == true ? current.Mapped : math::Vector4{1, 0, 0, -1};
            REQUIRE(scene.Meshes[object.Mesh].Tangents.GetSize() == 3);
            for (const math::Vector4& tangent : scene.Meshes[object.Mesh].Tangents)
            {
                CAPTURE(tangent.X, tangent.Y, tangent.Z, tangent.W);
                CHECK(math::Length(tangent - expected) < 1.0e-5F);
            }
        }
    }
}

TEST_CASE("A turned normal map does not turn the brush of an anisotropic metal",
          "[scene_cook][gltf][anisotropy][texture_transform]")
{
    namespace format = ludus::content::scene_format;
    struct Case final
    {
        std::string_view Transform;
        bool IsMappedBrushed = false;
    };
    const Case cases[] = {
        { .Transform = R"("offset":[0.5,0],"scale":[2,3])", .IsMappedBrushed = true },
        { .Transform = R"("rotation":1.5707963267948966)" },
        { .Transform = R"("offset":[1,0],"scale":[-1,1])" },
    };
    constexpr std::string_view BRUSH = R"("extensions":{"KHR_materials_anisotropy":{"anisotropyStrength":0.5}}})";
    for (const Case& current : cases)
    {
        CAPTURE(current.Transform);
        std::string info = R"({"index":0,"extensions":{"KHR_texture_transform":{)";
        info += current.Transform;
        info += "}}}";
        std::string mapped = R"({"name":"Mapped brush","normalTexture":)";
        mapped += info;
        mapped += ',';
        mapped += BRUSH;
        std::string flat = R"({"name":"Flat brush","pbrMetallicRoughness":{"baseColorTexture":)";
        flat += info;
        flat += "},";
        flat += BRUSH;
        ludus::resources::SceneDefinition scene;
        std::string report;
        ImportTextured(MakeTangentTriangles(mapped, flat), scene, report);
        INFO(report);
        CHECK((report.find("Mapped brush: KHR_materials_anisotropy uses the isotropic fallback") ==
               std::string::npos) == current.IsMappedBrushed);
        CHECK(report.find("Flat brush: KHR_materials_anisotropy") == std::string::npos);
        REQUIRE(scene.Objects.GetSize() == 2);
        for (const ludus::resources::SceneObject& object : scene.Objects)
        {
            const ludus::resources::SceneMaterial& material = scene.Materials[object.Material];
            const bool isBrushed = material.SurfaceTexture == format::NO_TEXTURE || current.IsMappedBrushed == true;
            CHECK((material.Scattering.Model == format::MaterialModel::AnisotropicMetal) == isBrushed);
            // The brush direction is the authored tangent wherever the material keeps its anisotropy.
            for (const math::Vector4& tangent : scene.Meshes[object.Mesh].Tangents)
            {
                CHECK((isBrushed == false || tangent == math::Vector4{1, 0, 0, -1}));
            }
        }
    }
}

TEST_CASE("glTF rejects KHR_texture_transform values it cannot apply", "[scene_cook][gltf][texture_transform]")
{
    const ludus::foundation::StaticArray<std::string_view, 1> buffers{{UNIT_UV_BUFFER}};
    for (const std::string_view transform :
         {R"("offset":[0])", R"("scale":2)", R"("rotation":"left")", R"("texCoord":-1)", R"("scale":[1e300,1])"})
    {
        CAPTURE(transform);
        SceneIr scene;
        DiagnosticLog log;
        CHECK(ReadGltf(MakeTexturedTriangles(
                           buffers,
                           R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{)"
                           R"("KHR_texture_transform":{)" +
                               std::string(transform) + R"(}}}}}],"textures":[{"source":0}])"),
                       scene,
                       log) == Status::Invalid);
        CHECK(HasCode(log, codes::MALFORMED_INPUT));
    }
}

TEST_CASE("glTF alphaMode MASK cooks a LUSCN v5 mask; BLEND stays opaque", "[scene_cook][gltf]")
{
    namespace format = ludus::content::scene_format;
    constexpr usize ALPHA = 3;
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(GetFixture("gltf/cutout/scene.gltf"), {}, result, error) == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
    CHECK(report.find("\"code\": \"ALPHA_APPROXIMATED\"") != std::string_view::npos); // BLEND.
    REQUIRE(decoded.Materials.GetSize() == 2);
    usize maskedCount = 0;
    for (const ludus::resources::SceneMaterial& material : decoded.Materials)
    {
        if (material.IsAlphaMasked == false)
        {
            CHECK(material.AlphaCutoff == 0);
            continue;
        }
        ++maskedCount;
        CHECK(material.AlphaCutoff == .25F);
        // Texture alpha 0, 64, 128, 255 times baseColorFactor alpha 0.5.
        const ludus::resources::SceneTexture& texture = decoded.Textures[material.Texture];
        REQUIRE(texture.Pixels.GetSize() == usize{4} * format::TEXEL_BYTES);
        const uint32 expected[] = {0, 32, 64, 128};
        for (usize i = 0; i < 4; ++i)
        {
            CHECK(texture.Pixels[i * format::TEXEL_BYTES + ALPHA] == expected[i]);
        }
    }
    CHECK(maskedCount == 1);
}

TEST_CASE("glTF normal, roughness and emissive maps cook into LUSCN v6 maps with tangents", "[scene_cook][gltf]")
{
    namespace format = ludus::content::scene_format;
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(GetFixture("gltf/maps/scene.gltf"), {}, result, error) == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 1);
    const ludus::resources::SceneMaterial& material = decoded.Materials[0];
    // The decorative emitter keeps its material's terms and maps.
    CHECK(material.Emission.X > 0.0F);
    CHECK(material.Roughness == .5F);
    REQUIRE(material.EmissionTexture != format::NO_TEXTURE);
    const ludus::resources::SceneTexture& emission = decoded.Textures[material.EmissionTexture];
    CHECK(emission.IsLinear == false);
    REQUIRE(emission.Pixels.GetSize() == usize{2} * format::TEXEL_BYTES);
    CHECK(emission.Pixels[0] == 255);
    CHECK(emission.Pixels[format::TEXEL_BYTES] == 0);
    REQUIRE(material.SurfaceTexture != format::NO_TEXTURE);
    CHECK(material.NormalScale == .5F);
    const ludus::resources::SceneTexture& surface = decoded.Textures[material.SurfaceTexture];
    CHECK(surface.IsLinear == true);
    CHECK(surface.Pixels[0] == 200); // Normal X and Y from the normal map.
    CHECK(surface.Pixels[1] == 128);
    CHECK(surface.Pixels[2] == 255); // No roughness or metallic texture: multipliers one.
    CHECK(surface.Pixels[3] == 255);
    // No TANGENT attribute: MikkTSpace tangents are generated and stored per vertex.
    REQUIRE(decoded.Meshes[0].Tangents.GetSize() == decoded.Meshes[0].Positions.GetSize());
    for (const ludus::foundation::math::Vector4& tangent : decoded.Meshes[0].Tangents)
    {
        CHECK(std::fabs(tangent.W) == 1.0F);
        CHECK(std::fabs(tangent.X) > .99F); // u increases along +x.
    }
    const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
    CHECK(report.find("NORMALMAP_DROPPED") == std::string_view::npos);
    CHECK(report.find("TANGENTS_GENERATED") != std::string_view::npos);
}

TEST_CASE("glTF fixture keeps hierarchy, instancing, cameras and punctual lights", "[scene_cook][gltf]")
{
    // The resolver borrows its root, spelled like a resolved cooker path ('/' separators).
    const std::string rootText = GetCanonicalPath(GetFixture("gltf/instanced"));
    NativeSourceResolver resolver(rootText);
    const std::string text = ReadFileText(JoinPath(rootText, "scene.gltf"));
    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(gltf::ReadScene(AsBytes(text), "scene.gltf", resolver, scene, log) == Status::Ok);
    CHECK(log.HasErrors() == false);
    REQUIRE(scene.DataFiles.GetSize() == 1);
    CHECK(scene.DataFiles[0].GetView() == "scene.bin");

    // The cube mesh is placed by two nodes: one object, two instances, one mirrored.
    REQUIRE(scene.Objects.GetSize() == 1);
    REQUIRE(scene.Instances.GetSize() == 2);
    CHECK(GetDeterminant(scene.Instances[0].Transform) > 0.0);
    CHECK(GetDeterminant(scene.Instances[1].Transform) < 0.0);
    // CubeA translation (-1, 0.5, 0); the mirrored cube sits under a 90-degree Y rotation.
    CHECK(scene.Instances[0].Transform.Elements[12] == -1.0);
    CHECK(std::fabs(scene.Instances[1].Transform.Elements[14] + 1.0) < 1e-12);
    CHECK(scene.WorldShapes.GetSize() == 3); // Floor, lamp, strip.

    // Interleaved cube: 24 vertices, uint8 indices, normals and uvs from stride 32.
    const IrMesh& cube = scene.Meshes[scene.Shapes[scene.Objects[0].Shapes[0]].Mesh];
    CHECK(cube.GetVertexCount() == 24);
    CHECK(cube.Indices.GetSize() == 36);
    CHECK(cube.Normals.GetSize() == 72);
    CHECK(cube.Uvs.GetSize() == 48);
    CHECK(cube.Normals[2] == 1.0F); // First face points +Z.

    // The four-vertex strip becomes two triangles (0 1 2) (2 1 3) with consistent
    // winding; without NORMAL every corner gets its own vertex for flat normals.
    bool hasStrip = false;
    for (const uint32 shape : scene.WorldShapes)
    {
        const IrMesh& mesh = scene.Meshes[scene.Shapes[shape].Mesh];
        if (mesh.GetVertexCount() == 6 && mesh.Indices.GetSize() == 6 && mesh.Positions[0] == 2.0F)
        {
            hasStrip = true;
            CHECK(mesh.Normals.IsEmpty());
            const float32 expectedX[6] = {2.0F, 2.0F, 2.5F, 2.5F, 2.0F, 2.5F};
            const float32 expectedY[6] = {0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 1.0F};
            for (usize corner = 0; corner < 6; ++corner)
            {
                CHECK(mesh.Indices[corner] == corner);
                CHECK(mesh.Positions[corner * 3] == expectedX[corner]);
                CHECK(mesh.Positions[corner * 3 + 1] == expectedY[corner]);
            }
        }
    }
    CHECK(hasStrip);

    REQUIRE(scene.Camera.IsPresent);
    CHECK(scene.Camera.Eye.Z == 6.0);
    CHECK(scene.Camera.Target.Z == 5.0);
    CHECK(scene.Camera.VerticalFov == 0.8);
    CHECK(scene.Camera.AspectRatio == 1.5);
    CHECK(scene.Camera.FarClip == 100.0);

    REQUIRE(scene.AnalyticLights.GetSize() == 2);
    const IrAnalyticLight& spot = scene.AnalyticLights[0];
    CHECK(spot.Kind == IrLightKind::Spot);
    CHECK(spot.PositionWorld.Y == 3.0);
    CHECK(std::fabs(spot.DirectionWorld.Y + 1.0) < 1e-12); // -Z rotated to point down.
    CHECK(std::fabs(spot.InnerAngleDegrees - 0.3 * 180.0 / 3.141592653589793) < 1e-9);
    CHECK(spot.Scale == 50.0); // White: intensity x luminance(1, 1, 1).
    CHECK(scene.AnalyticLights[1].Kind == IrLightKind::Directional);
    CHECK(scene.Lights.Spot == 1);
    CHECK(scene.Lights.Distant == 1);

    // Materials: metallic-roughness texture channels, emissive strength, defaults.
    bool hasMetal = false;
    bool hasGlow = false;
    bool hasDefault = false;
    for (const IrMaterial& material : scene.Materials)
    {
        if (material.Name.GetView() == "Metal")
        {
            hasMetal = true;
            CHECK(material.MetallicTexture == material.RoughnessTexture);
            CHECK(material.MetallicChannel == 2);
            CHECK(material.RoughnessChannel == 1);
            CHECK(material.IsDoubleSided);
            CHECK(material.NormalTexture != IR_NONE);
            CHECK(scene.Textures[material.MetallicTexture].EmbeddedImage != IR_NONE); // Data URI.
        }
        if (material.Name.GetView() == "Glow")
        {
            hasGlow = true;
            CHECK(material.Emission[0] == 4.0);
            CHECK(material.Emission[2] == 1.0);
            CHECK(material.AlphaMode == IrAlphaMode::Mask);
        }
        if (material.Name.GetView() == "(glTF default)")
        {
            hasDefault = true;
            CHECK(material.BaseColour[0] == 1.0);
            CHECK(material.Metallic == 1.0);
        }
    }
    CHECK(hasMetal);
    CHECK(hasGlow);
    CHECK(hasDefault);
    CHECK(HasCode(log, codes::EXTENSION_IGNORED));
    CHECK(HasCode(log, codes::NORMALMAP_DROPPED) == false); // Tangent-space maps are stored (LUSCN v6).
    CHECK(HasCode(log, codes::SIDEDNESS_IGNORED));
}

TEST_CASE("glTF JSON with external files and the equivalent GLB cook identical bundles", "[scene_cook][gltf]")
{
    BestEffortResult separate;
    BestEffortResult embedded;
    BestEffortResult detected;
    CookError error;
    REQUIRE(ImportGltfBestEffort(GetFixture("gltf/instanced/scene.gltf"), {}, separate, error) == true);
    REQUIRE(ImportGltfBestEffort(GetFixture("gltf/embedded/scene.glb"), {}, embedded, error) == true);
    REQUIRE(ImportSceneBestEffort(GetFixture("gltf/embedded/scene.glb"), {}, detected, error) == true);
    CHECK(detected.Format == SceneSourceFormat::Gltf);
    REQUIRE(separate.Bundle.GetSize() == embedded.Bundle.GetSize());
    CHECK(std::memcmp(separate.Bundle.GetData(), embedded.Bundle.GetData(), separate.Bundle.GetSize()) == 0);
    REQUIRE(embedded.Bundle.GetSize() == detected.Bundle.GetSize());
    CHECK(std::memcmp(embedded.Bundle.GetData(), detected.Bundle.GetData(), embedded.Bundle.GetSize()) == 0);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(separate.Bundle.GetData(), separate.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    CHECK(separate.Summary.SourcePlacements == 5);
    CHECK(separate.Summary.CookedMaterials == decoded.Materials.GetSize());
    CHECK(decoded.Lights.GetSize() == 2);
    bool hasMetal = false;
    for (const ludus::resources::SceneMaterial& material : decoded.Materials)
    {
        // Metal: factors 1 stay the multipliers of the surface map, which carries the normal map
        // (RG), metallicRoughnessTexture green 128 (B, roughness) and blue 255 (A, metallic).
        if (material.Metallic == 1.0F && material.Roughness == 1.0F &&
            material.SurfaceTexture != ludus::content::scene_format::NO_TEXTURE)
        {
            const ludus::resources::SceneTexture& surface = decoded.Textures[material.SurfaceTexture];
            hasMetal = surface.IsLinear == true && surface.Pixels[2] == 128 && surface.Pixels[3] == 255 &&
                       material.NormalScale == 1.0F;
        }
    }
    CHECK(hasMetal);
    bool hasTangent = false;
    for (const ludus::resources::SceneMesh& mesh : decoded.Meshes)
    {
        for (const ludus::foundation::math::Vector4& tangent : mesh.Tangents)
        {
            hasTangent = hasTangent == true || tangent.W != 0.0F;
        }
    }
    CHECK(hasTangent == true);
    const std::string_view report(reinterpret_cast<const char*>(separate.Report.GetData()), separate.Report.GetSize());
    CHECK(report.find("\"importer\": \"gltf-best-effort-v1\"") != std::string_view::npos);
    CHECK(report.find("\"source\": \"scene\"") != std::string_view::npos); // The authored camera.
    CHECK(report.find("TANGENTS_GENERATED") != std::string_view::npos);
    // The data-URI JPEG decodes to its 8x8 texture.
    BestEffortResult jpeg;
    REQUIRE(ImportGltfBestEffort(GetFixture("gltf/data-uri/scene.gltf"), {}, jpeg, error) == true);
    const std::string_view jpegReport(reinterpret_cast<const char*>(jpeg.Report.GetData()), jpeg.Report.GetSize());
    CHECK(jpegReport.find("\"texture\": \"scene.gltf#images[0]\"") != std::string_view::npos);
    CHECK(jpegReport.find("\"texture_width\": 8") != std::string_view::npos);
}

TEST_CASE("glTF keeps a bounded creator credit and explains one that is too long", "[scene_cook][gltf]")
{
    constexpr std::string_view VERSION = R"("version":"2.0")";
    const auto makeCredited = [&](const std::string& credit) {
        std::string text = MakeTriangle();
        text.insert(text.find(VERSION), R"("copyright":")" + credit + R"(",)");
        return text;
    };
    SceneIr kept;
    DiagnosticLog keptLog;
    REQUIRE(ReadGltf(makeCredited(R"(\u00a9 Ada \"A\" Example)"), kept, keptLog) == Status::Ok);
    CHECK(kept.Copyright.GetView() == "\xc2\xa9 Ada \"A\" Example");
    CHECK(HasCode(keptLog, codes::METADATA_IGNORED) == false);

    SceneIr longest;
    DiagnosticLog longestLog;
    REQUIRE(ReadGltf(makeCredited(std::string(gltf::MAX_CREDIT_BYTES, 'a')), longest, longestLog) == Status::Ok);
    CHECK(longest.Copyright.GetView().size() == gltf::MAX_CREDIT_BYTES);
    CHECK(HasCode(longestLog, codes::METADATA_IGNORED) == false);

    SceneIr dropped;
    DiagnosticLog droppedLog;
    REQUIRE(ReadGltf(makeCredited(std::string(gltf::MAX_CREDIT_BYTES + 1, 'a')), dropped, droppedLog) == Status::Ok);
    CHECK(dropped.Copyright.IsEmpty() == true);
    CHECK(dropped.Meshes.GetSize() == 1);
    CHECK(droppedLog.CountOccurrences(codes::METADATA_IGNORED) == 1);
}

TEST_CASE("glTF attribute reports distinguish unsupported data from mismatched counts", "[scene_cook][gltf]")
{
    // The first two primitives repeat the same optional metadata. Only the last has a malformed UV count.
    constexpr std::string_view SOURCE = R"gltf({
        "asset":{"version":"2.0"},
        "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
        "meshes":[{"primitives":[
            {"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1,"_PIVOT":0}},
            {"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1,"_PIVOT":0}},
            {"attributes":{"POSITION":0,"TEXCOORD_0":2}}
        ]}],
        "buffers":[{"byteLength":60,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/"}],
        "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24}],
        "accessors":[
            {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
            {"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},
            {"bufferView":1,"componentType":5126,"count":2,"type":"VEC2"}
        ]
    })gltf";
    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(ReadGltf(SOURCE, scene, log) == Status::Ok);
    REQUIRE(log.HasErrors() == false);
    REQUIRE(scene.Meshes.GetSize() == 3);
    REQUIRE(scene.Meshes[0].Uvs.GetSize() == 6);
    CHECK(scene.Meshes[0].Uvs[2] == 1);
    CHECK(scene.Meshes[1].Uvs.GetSize() == 6);
    CHECK(scene.Meshes[2].Uvs.IsEmpty() == true);
    CHECK(scene.Meshes[2].Indices.GetSize() == 3);
    CHECK(log.CountOccurrences(codes::ATTRIBUTE_IGNORED) == 5);

    const auto findMessage =
        [&](std::string_view name, DiagnosticSeverity severity, uint32 occurrences) -> std::string_view {
        for (const Diagnostic& entry : log.GetEntries())
        {
            if (entry.Code.GetView() == codes::ATTRIBUTE_IGNORED && entry.Message.GetView().contains(name) == true)
            {
                CHECK(entry.Severity == severity);
                CHECK(entry.Count == occurrences);
                return entry.Message.GetView();
            }
        }
        return {};
    };
    const std::string_view extraUvs = findMessage("TEXCOORD_1", DiagnosticSeverity::Info, 2);
    CHECK(extraUvs.contains("re-export") == true);
    CHECK(extraUvs.contains("TEXCOORD_0") == true);
    CHECK(findMessage("_PIVOT", DiagnosticSeverity::Info, 2).contains("bake") == true);
    const std::string_view mismatch = findMessage("attribute dropped", DiagnosticSeverity::Warning, 1);
    CHECK(mismatch.contains("TEXCOORD_0 count 2") == true);
    CHECK(mismatch.contains("POSITION count 3") == true);
    CHECK(mismatch.contains("one value per vertex") == true);

    ScratchDirectory scratch;
    const std::string path = scratch.GetPath("attributes.gltf");
    WriteFile(path, SOURCE);
    for (const bool isDryRun : {true, false})
    {
        CAPTURE(isDryRun);
        BestEffortOptions options;
        options.IsDryRun = isDryRun;
        BestEffortResult result;
        CookError error;
        REQUIRE(ImportGltfBestEffort(path, options, result, error) == true);
        const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
        CHECK(report.contains("TEXCOORD_1") == true);
        CHECK(report.contains("_PIVOT") == true);
        CHECK(report.contains("one value per vertex") == true);
        CHECK(result.Bundle.IsEmpty() == isDryRun);
    }
}

TEST_CASE("glTF morph fallback reports how to retain a static pose", "[scene_cook][gltf]")
{
    ScratchDirectory scratch;
    const std::string source = scratch.GetPath("morph.gltf");
    // The default weight is 1 and the target raises the third vertex out of the base triangle's plane.
    WriteFile(source, R"gltf({
        "asset":{"version":"2.0"},
        "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
        "meshes":[{"weights":[1],"primitives":[{"attributes":{"POSITION":0},"targets":[{"POSITION":1}]}]}],
        "buffers":[{"byteLength":72,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAIA/"}],
        "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36}],
        "accessors":[
            {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
            {"bufferView":1,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,0,1]}
        ]
    })gltf");

    for (const bool isDryRun : {true, false})
    {
        CAPTURE(isDryRun);
        BestEffortOptions options;
        options.IsDryRun = isDryRun;
        BestEffortResult result;
        CookError error;
        REQUIRE(ImportGltfBestEffort(source, options, result, error) == true);
        const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
        CHECK(report.find("\"code\": \"ANIMATION_IGNORED\"") != std::string_view::npos);
        CHECK(report.find("Morph targets are ignored. The importer uses the base geometry.") != std::string_view::npos);
        CHECK(report.find("bake the desired pose to a static mesh and re-export it") != std::string_view::npos);

        if (isDryRun == true)
        {
            CHECK(result.Bundle.IsEmpty() == true);
            continue;
        }
        ludus::resources::SceneDefinition decoded;
        REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
                ludus::resources::Status::Ok);
        REQUIRE(decoded.Meshes.GetSize() == 1);
        REQUIRE(decoded.Meshes[0].Positions.GetSize() == 3);
        for (const math::Vector3& positionMesh : decoded.Meshes[0].Positions)
        {
            CHECK(positionMesh.Z == 0);
        }
    }
}

TEST_CASE("glTF extension policy: required unsupported fails, optional is reported", "[scene_cook][gltf]")
{
    SceneIr scene;
    DiagnosticLog log;
    CHECK(ReadGltf(MakeTriangle(R"(,"extensionsUsed":["KHR_materials_iridescence","KHR_materials_clearcoat"],)"
                                R"("extensionsRequired":["KHR_materials_iridescence"])"),
                   scene,
                   log) == Status::Invalid);
    REQUIRE(log.GetEntries().GetSize() == 2);
    CHECK(log.GetEntries()[0].Code.GetView() == codes::EXTENSION_REQUIRED);
    CHECK(log.GetEntries()[0].Message.GetView().find("KHR_materials_iridescence") != std::string_view::npos);
    CHECK(log.GetEntries()[0].Message.GetView().find("Re-export") != std::string_view::npos);
    CHECK(log.GetEntries()[1].Code.GetView() == codes::EXTENSION_IGNORED);
    CHECK(log.GetEntries()[1].Message.GetView().find("KHR_materials_clearcoat") != std::string_view::npos);

    SceneIr optional;
    DiagnosticLog optionalLog;
    CHECK(ReadGltf(MakeTriangle(R"(,"extensionsUsed":["KHR_materials_clearcoat"])"), optional, optionalLog) ==
          Status::Ok);
    CHECK(HasCode(optionalLog, codes::EXTENSION_IGNORED));

    SceneIr quantized;
    DiagnosticLog quantizedLog;
    CHECK(ReadGltf(MakeTriangle(R"(,"extensionsRequired":["KHR_mesh_quantization"])"), quantized, quantizedLog) ==
          Status::Ok);

    SceneIr animated;
    DiagnosticLog animatedLog;
    CHECK(ReadGltf(MakeTriangle(R"(,"animations":[{"channels":[],"samplers":[]}])", {}, R"(,"targets":[{}])"),
                   animated,
                   animatedLog) == Status::Ok);
    CHECK(animatedLog.CountOccurrences(codes::ANIMATION_IGNORED) == 2);

    SceneIr sparse;
    DiagnosticLog sparseLog;
    CHECK(ReadGltf(MakeTriangle({}, R"(,"sparse":{"count":1})"), sparse, sparseLog) == Status::Invalid);
    CHECK(HasCode(sparseLog, codes::PRIMITIVE_SKIPPED));

    SceneIr lines;
    DiagnosticLog linesLog;
    CHECK(ReadGltf(MakeTriangle({}, {}, R"(,"mode":1)"), lines, linesLog) == Status::Invalid);
    CHECK(HasCode(linesLog, codes::PRIMITIVE_SKIPPED));

    SceneIr version;
    DiagnosticLog versionLog;
    CHECK(ReadGltf(R"({"asset":{"version":"1.0"}})", version, versionLog) == Status::Invalid);
    CHECK(HasCode(versionLog, codes::UNSUPPORTED_FEATURE));
}

TEST_CASE("glTF compressed alternatives preserve a core texture source and explain a missing fallback",
          "[scene_cook][gltf]")
{
    // Khronos KHR_texture_basisu examples with and without a fallback image.
    // https://github.com/KhronosGroup/glTF/blob/main/extensions/2.0/Khronos/KHR_texture_basisu/README.md
    ScratchDirectory scratch;
    for (const bool hasCoreSource : {true, false})
    {
        CAPTURE(hasCoreSource);
        const std::string extra =
            std::string(R"(,"extensionsUsed":["KHR_texture_basisu"],"images":[)") + std::string(RED_BLACK_IMAGE) +
            R"(,{"uri":"alternate.ktx2"}],"textures":[{"source":0},{)" +
            (hasCoreSource == true ? R"("source":0,)" : "") +
            R"("extensions":{"KHR_texture_basisu":{"source":1}}}],"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":1}}}])";
        WriteFile(scratch.GetPath("scene.gltf"), MakeTriangle(extra, {}, R"(,"material":0)"));
        BestEffortResult result;
        CookError error;
        REQUIRE(ImportGltfBestEffort(scratch.GetPath("scene.gltf"), {}, result, error) == true);
        const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
        CHECK(report.contains(codes::EXTENSION_IGNORED) == true);
        CHECK(report.contains(codes::TEXTURE_UNREADABLE) == (hasCoreSource == false));
        ludus::resources::SceneDefinition decoded;
        REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
                ludus::resources::Status::Ok);
        REQUIRE(decoded.Materials.GetSize() == 1);
        const ludus::resources::SceneTexture& texture = decoded.Textures[decoded.Materials[0].Texture];
        if (hasCoreSource == true)
        {
            CHECK(texture.Width == 2);
            CHECK(texture.Pixels[0] == 255);
            CHECK(texture.Pixels[1] == 0);
        }
        else
        {
            // No core image: the default material falls back to an opaque white swatch.
            for (const ludus::foundation::core::uint8 channel : texture.Pixels)
            {
                CHECK(channel == 255);
            }
            CHECK(report.contains("textures[1].source") == true);
            CHECK(report.contains("Skipped the baseColor texture") == true);
            CHECK(report.contains("Re-export") == true);
            CHECK(report.contains("PNG or JPEG") == true);
        }
    }
    SceneIr scene;
    DiagnosticLog log;
    CHECK(ReadGltf(
              MakeTriangle(R"(,"extensionsUsed":["KHR_texture_basisu"],"extensionsRequired":["KHR_texture_basisu"])"),
              scene,
              log) == Status::Invalid);
    CHECK(log.CountOccurrences(codes::EXTENSION_REQUIRED) == 1);
    CHECK(HasCode(log, codes::EXTENSION_IGNORED) == false);
}

TEST_CASE("glTF Draco diagnostics explain the export repair and preserve the raw fallback", "[scene_cook][gltf]")
{
    constexpr std::string_view USED = R"(,"extensionsUsed":["KHR_draco_mesh_compression"])";
    constexpr std::string_view REQUIRED =
        R"(,"extensionsUsed":["KHR_draco_mesh_compression"],"extensionsRequired":["KHR_draco_mesh_compression"])";
    constexpr std::string_view PRIMITIVE =
        R"(,"extensions":{"KHR_draco_mesh_compression":{"bufferView":0,"attributes":{"POSITION":0}}})";
    constexpr std::string_view REPAIR = "Re-export with Draco mesh compression disabled.";

    // The payload is ordinary triangle data. The optional extension is ignored,
    // so only its declaration and the presence of raw accessor data matter here.
    const std::string optional = MakeTriangle(USED, {}, PRIMITIVE);
    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(ReadGltf(optional, scene, log) == Status::Ok);
    CHECK(log.CountOccurrences(codes::EXTENSION_IGNORED) == 1);
    CHECK(log.CountOccurrences(codes::PRIMITIVE_SKIPPED) == 0);
    REQUIRE(scene.Meshes.GetSize() == 1);
    REQUIRE(scene.Meshes[0].GetVertexCount() == 3);
    CHECK(scene.Meshes[0].Positions[3] == 1);
    CHECK(scene.Meshes[0].Positions[7] == 1);

    std::string missingFallback = optional;
    constexpr std::string_view RAW_VIEW = R"("accessors":[{"bufferView":0,)";
    constexpr std::string_view NO_RAW_VIEW = R"("accessors":[{)";
    const usize accessor = missingFallback.find(RAW_VIEW);
    REQUIRE(accessor != std::string::npos);
    missingFallback.replace(accessor, RAW_VIEW.size(), NO_RAW_VIEW);
    SceneIr missingScene;
    DiagnosticLog missingLog;
    CHECK(ReadGltf(missingFallback, missingScene, missingLog) == Status::Invalid);
    REQUIRE(missingLog.CountOccurrences(codes::PRIMITIVE_SKIPPED) == 1);
    for (const Diagnostic& diagnostic : missingLog.GetEntries())
    {
        if (diagnostic.Code.GetView() == codes::PRIMITIVE_SKIPPED)
        {
            CHECK(diagnostic.Message.GetView().find(REPAIR) != std::string_view::npos);
        }
    }

    ScratchDirectory scratch;
    const std::string entry = scratch.GetPath("scene.gltf");
    const usize declaration = missingFallback.find(USED);
    REQUIRE(declaration != std::string::npos);
    missingFallback.replace(declaration, USED.size(), REQUIRED);
    WriteFile(entry, missingFallback);
    for (const bool isDryRun : {true, false})
    {
        CAPTURE(isDryRun);
        BestEffortOptions options;
        options.IsDryRun = isDryRun;
        BestEffortResult rejected;
        CookError error;
        CHECK(ImportGltfBestEffort(entry, options, rejected, error) == false);
        CHECK(error.Message.View().find(REPAIR) != std::string_view::npos);
        CHECK(rejected.Bundle.IsEmpty() == true);
        REQUIRE(rejected.Report.IsEmpty() == false);
        const std::string_view report(reinterpret_cast<const char*>(rejected.Report.GetData()),
                                      rejected.Report.GetSize());
        CHECK(report.find(codes::EXTENSION_REQUIRED) != std::string_view::npos);
        CHECK(report.find(codes::EXTENSION_IGNORED) == std::string_view::npos);
        CHECK(report.find(REPAIR) != std::string_view::npos);
    }

    EditorSceneRequest request;
    request.Operation = EditorSceneOperation::PreviewImport;
    request.Source = scratch.Path;
    AssetOptions options;
    options.SourceEntry = "scene.gltf";
    EditorSceneResult preview;
    AssetError previewError;
    CHECK(OperateEditorScene(request, options, preview, previewError) == false);
    CHECK(preview.Response.IsEmpty() == true);
    CHECK(previewError.Message.View().find(REPAIR) != std::string_view::npos);
}

TEST_CASE("glTF unlit fallback explains the lighting change and re-export in World preview",
          "[scene_cook][gltf][unlit]")
{
    ScratchDirectory scratch;
    const std::string entry = scratch.GetPath("scene.gltf");
    constexpr std::string_view UNLIT_MATERIAL =
        R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[1,0.5,0,1],"metallicFactor":0.5},)"
        R"("extensions":{"KHR_materials_unlit":{}}}])";
    const std::string optional =
        std::string(R"(,"extensionsUsed":["KHR_materials_unlit"],)") + std::string(UNLIT_MATERIAL);
    WriteFile(entry, MakeTriangle(optional, {}, R"(,"material":0)"));

    constexpr std::string_view FALLBACK =
        "materials[0]: KHR_materials_unlit was skipped. The metallic-roughness fallback responds to scene lighting.";
    constexpr std::string_view REPAIR = "Re-export with a metallic-roughness material.";
    BestEffortOptions dryRun;
    dryRun.IsDryRun = true;
    BestEffortResult plan;
    CookError error;
    REQUIRE(ImportGltfBestEffort(entry, dryRun, plan, error) == true);
    const std::string_view report(reinterpret_cast<const char*>(plan.Report.GetData()), plan.Report.GetSize());
    CHECK(report.find(codes::MATERIAL_APPROXIMATED) != std::string_view::npos);
    CHECK(report.find(FALLBACK) != std::string_view::npos);
    CHECK(report.find(REPAIR) != std::string_view::npos);

    EditorSceneRequest request;
    request.Operation = EditorSceneOperation::PreviewImport;
    request.Source = scratch.Path;
    AssetOptions previewOptions;
    previewOptions.SourceEntry = "scene.gltf";
    EditorSceneResult preview;
    AssetError previewError;
    REQUIRE(OperateEditorScene(request, previewOptions, preview, previewError) == true);
    const std::string_view previewText(reinterpret_cast<const char*>(preview.Response.GetData()),
                                       preview.Response.GetSize());
    CHECK(previewText.find(R"("code":"MATERIAL_APPROXIMATED")") != std::string_view::npos);
    CHECK(previewText.find(R"("severity":"warning")") != std::string_view::npos);
    CHECK(previewText.find(FALLBACK) != std::string_view::npos);
    CHECK(previewText.find(REPAIR) != std::string_view::npos);

    BestEffortResult cooked;
    REQUIRE(ImportGltfBestEffort(entry, {}, cooked, error) == true);
    const std::string_view cookedReport(reinterpret_cast<const char*>(cooked.Report.GetData()),
                                        cooked.Report.GetSize());
    CHECK(cookedReport.find(FALLBACK) != std::string_view::npos);
    CHECK(cookedReport.find(REPAIR) != std::string_view::npos);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(cooked.Bundle.GetData(), cooked.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 1);
    CHECK(decoded.Materials[0].Metallic == 0.5F);
    CHECK(decoded.Materials[0].Roughness == 1.0F);

    const std::string required = optional + R"(,"extensionsRequired":["KHR_materials_unlit"])";
    WriteFile(entry, MakeTriangle(required, {}, R"(,"material":0)"));
    BestEffortResult rejected;
    CHECK(ImportGltfBestEffort(entry, {}, rejected, error) == false);
    CHECK(rejected.Bundle.IsEmpty() == true);
    const std::string_view rejectedReport(reinterpret_cast<const char*>(rejected.Report.GetData()),
                                          rejected.Report.GetSize());
    CHECK(rejectedReport.find(codes::EXTENSION_REQUIRED) != std::string_view::npos);
    CHECK(rejectedReport.find(FALLBACK) == std::string_view::npos);
}

TEST_CASE("Optional glTF iridescence cooks the base material and explains the fallback", "[scene_cook][gltf]")
{
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("film.gltf"),
              MakeTriangle(R"(,"extensionsUsed":["KHR_materials_iridescence"],"materials":[{)"
                           R"("pbrMetallicRoughness":{"baseColorFactor":[1,0.5,0,1],"metallicFactor":0.5},)"
                           R"("extensions":{"KHR_materials_iridescence":{"iridescenceFactor":1}}}])",
                           {},
                           R"(,"material":0)"));
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(scratch.GetPath("film.gltf"), {}, result, error) == true);
    const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
    CHECK(report.find("MATERIAL_APPROXIMATED") != std::string_view::npos);
    CHECK(
        report.find(
            "KHR_materials_iridescence was skipped. The imported material uses the base metallic-roughness inputs.") !=
        std::string_view::npos);

    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 1);
    const ludus::resources::SceneMaterial& material = decoded.Materials[0];
    CHECK(material.Metallic == 0.5F);
    CHECK(material.Roughness == 1.0F);
    REQUIRE(material.Texture < decoded.Textures.GetSize());
    const ludus::resources::SceneTexture& texture = decoded.Textures[material.Texture];
    constexpr uint32 FULL_SRGB_BYTE = 255;
    constexpr uint32 HALF_LINEAR_SRGB_BYTE = 188;
    CHECK(texture.Pixels[0] == FULL_SRGB_BYTE);
    CHECK(texture.Pixels[1] == HALF_LINEAR_SRGB_BYTE);
    CHECK(texture.Pixels[2] == 0);
}

TEST_CASE("Skipped glTF material extensions name the source material, the repair and the core fallback",
          "[scene_cook][gltf]")
{
    constexpr std::string_view MATERIALS =
        R"("materials":[{"name":"Plain"},)"
        R"({"name":"Tinted","pbrMetallicRoughness":{"baseColorFactor":[1,0.5,0,1],"metallicFactor":0.25,)"
        R"("roughnessFactor":0.75},"extensions":{"KHR_materials_pbrSpecularGlossiness":)"
        R"({"diffuseFactor":[0,0,1,1],"specularFactor":[0,1,0],"glossinessFactor":1}}},)"
        R"({"name":"Glass","extensions":{"KHR_materials_transmission":{"transmissionFactor":1}}},)"
        R"({"name":"Paint","extensions":{"KHR_materials_clearcoat":{"clearcoatFactor":1}}}])";
    // The primitives visit the materials out of order, so an import-order index would differ from the source index.
    constexpr std::string_view PRIMITIVES = R"(,"material":3},{"attributes":{"POSITION":0},"material":1},)"
                                            R"({"attributes":{"POSITION":0},"material":2},)"
                                            R"({"attributes":{"POSITION":0},"material":0)";
    constexpr std::string_view USED =
        R"("extensionsUsed":["KHR_materials_pbrSpecularGlossiness","KHR_materials_transmission",)"
        R"("KHR_materials_clearcoat"],)";
    constexpr std::string_view TINTED_WARNING =
        "materials[1]: Re-export with core metallic-roughness inputs. KHR_materials_pbrSpecularGlossiness was "
        "skipped. The imported material uses the base metallic-roughness inputs.";
    constexpr std::string_view GLASS_WARNING =
        "materials[2]: Re-export with core metallic-roughness inputs. KHR_materials_transmission was skipped. The "
        "imported material uses the base metallic-roughness inputs.";
    constexpr std::string_view PAINT_WARNING =
        "materials[3]: Re-export with core metallic-roughness inputs. KHR_materials_clearcoat was skipped. The "
        "imported material uses the base metallic-roughness inputs.";
    const std::string source = MakeTriangle("," + std::string(USED) + std::string(MATERIALS), {}, PRIMITIVES);

    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(ReadGltf(source, scene, log) == Status::Ok);
    CHECK(CountMessages(log, codes::MATERIAL_APPROXIMATED, TINTED_WARNING) == 1);
    CHECK(CountMessages(log, codes::MATERIAL_APPROXIMATED, PAINT_WARNING) == 1);
    CHECK(CountMessages(log, codes::TRANSMISSION_DROPPED, GLASS_WARNING) == 1);
    CHECK(log.CountOccurrences(codes::MATERIAL_APPROXIMATED) == 2);
    CHECK(log.CountOccurrences(codes::TRANSMISSION_DROPPED) == 1);

    // The skipped values must not reach the core inputs.
    REQUIRE(scene.Materials.GetSize() == 4);
    const IrMaterial& tinted = scene.Materials[1];
    REQUIRE(tinted.Name.GetView() == "Tinted");
    CHECK(tinted.BaseColour[0] == 1.0);
    CHECK(tinted.BaseColour[1] == 0.5);
    CHECK(tinted.BaseColour[2] == 0.0);
    CHECK(tinted.Metallic == 0.25);
    CHECK(tinted.Roughness == 0.75);
    CHECK(tinted.IsApproximated == true);
    REQUIRE(scene.Materials[3].Name.GetView() == "Plain");
    CHECK(scene.Materials[3].IsApproximated == false);

    ScratchDirectory scratch;
    const std::string entry = scratch.GetPath("scene.gltf");
    WriteFile(entry, source);
    EditorSceneRequest request;
    request.Operation = EditorSceneOperation::PreviewImport;
    request.Source = scratch.Path;
    AssetOptions options;
    options.SourceEntry = "scene.gltf";
    EditorSceneResult preview;
    AssetError previewError;
    REQUIRE(OperateEditorScene(request, options, preview, previewError) == true);
    const std::string_view previewText(reinterpret_cast<const char*>(preview.Response.GetData()),
                                       preview.Response.GetSize());
    BestEffortResult cooked;
    CookError error;
    REQUIRE(ImportGltfBestEffort(entry, {}, cooked, error) == true);
    CHECK(cooked.Bundle.IsEmpty() == false);
    const std::string_view report(reinterpret_cast<const char*>(cooked.Report.GetData()), cooked.Report.GetSize());
    for (const std::string_view warning : {TINTED_WARNING, GLASS_WARNING, PAINT_WARNING})
    {
        CAPTURE(warning);
        CHECK(previewText.find(warning) != std::string_view::npos);
        CHECK(report.find(warning) != std::string_view::npos);
    }

    WriteFile(entry,
              MakeTriangle(R"(,"extensionsRequired":["KHR_materials_pbrSpecularGlossiness"],)" + std::string(USED) +
                               std::string(MATERIALS),
                           {},
                           PRIMITIVES));
    BestEffortResult rejected;
    CHECK(ImportGltfBestEffort(entry, {}, rejected, error) == false);
    CHECK(rejected.Bundle.IsEmpty() == true);
    const std::string_view rejectedReport(reinterpret_cast<const char*>(rejected.Report.GetData()),
                                          rejected.Report.GetSize());
    CHECK(rejectedReport.find(codes::EXTENSION_REQUIRED) != std::string_view::npos);
    CHECK(rejectedReport.find(codes::MATERIAL_APPROXIMATED) == std::string_view::npos);
}

TEST_CASE("A long glTF material extension name cannot displace the material index and repair", "[scene_cook][gltf]")
{
    const std::string name = "VENDOR_materials_" + std::string(400, 'x');
    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(ReadGltf(MakeTriangle(R"(,"materials":[{"extensions":{")" + name + R"(":{}}}])", {}, R"(,"material":0)"),
                     scene,
                     log) == Status::Ok);
    REQUIRE(log.GetEntries().GetSize() == 1);
    const Diagnostic& warning = log.GetEntries()[0];
    CHECK(warning.Code.GetView() == codes::MATERIAL_APPROXIMATED);
    CHECK(warning.Severity == DiagnosticSeverity::Warning);
    CHECK(warning.Message.GetView().starts_with(
              "materials[0]: Re-export with core metallic-roughness inputs. VENDOR_materials_xxx") == true);
    CHECK(warning.Message.GetView().size() < name.size());
}

TEST_CASE("Skipped glTF material extensions keep the diagnostics cap and the full count", "[scene_cook][gltf]")
{
    constexpr usize MATERIAL_COUNT = 20;
    constexpr usize ENTRY_CAP = 16;
    std::string materials = R"(,"materials":[)";
    std::string primitives = R"(,"material":0)";
    for (usize i = 0; i < MATERIAL_COUNT; ++i)
    {
        materials += i == 0 ? "" : ",";
        materials += R"({"extensions":{"KHR_materials_pbrSpecularGlossiness":{}}})";
        if (i != 0)
        {
            primitives += R"(},{"attributes":{"POSITION":0},"material":)" + std::to_string(i);
        }
    }
    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(ReadGltf(MakeTriangle(materials + "]", {}, primitives), scene, log) == Status::Ok);
    CHECK(scene.Materials.GetSize() == MATERIAL_COUNT);
    REQUIRE(log.GetEntries().GetSize() == ENTRY_CAP);
    CHECK(log.CountOccurrences(codes::MATERIAL_APPROXIMATED) == MATERIAL_COUNT);
    for (usize i = 0; i < ENTRY_CAP; ++i)
    {
        CAPTURE(i);
        CHECK(log.GetEntries()[i].Message.GetView().starts_with("materials[" + std::to_string(i) + "]: Re-export") ==
              true);
    }
}

TEST_CASE("glTF malformed containers, JSON and references fail without partial output", "[scene_cook][gltf]")
{
    const std::string glb = ReadFileText(GetFixture("gltf/embedded/scene.glb"));
    for (const usize length : {usize{3}, usize{11}, usize{19}, usize{100}, glb.size() - 1})
    {
        INFO("GLB truncated to " << length);
        SceneIr scene;
        DiagnosticLog log;
        CHECK(ReadGltf(std::string_view(glb).substr(0, length), scene, log) == Status::Invalid);
        CHECK(log.HasErrors());
    }
    struct Case
    {
        std::string Text;
        std::string_view Code;
    };
    const Case cases[] = {
        {R"({"asset":{"version":"2.0"},)", codes::MALFORMED_INPUT},
        {R"([1,2,3])", codes::MALFORMED_INPUT},
        {R"({"asset":{}})", codes::MALFORMED_INPUT},
        // Accessor count beyond its view (bounded before any allocation).
        {MakeTriangle({}, R"(,"count":4000000000)"), codes::MALFORMED_INPUT},
        // Out-of-range accessor and buffer view offsets.
        {MakeTriangle({}, R"(,"byteOffset":4)"), codes::MALFORMED_INPUT},
        // Node cycle.
        {R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"children":[1]},{"children":[0]}]})",
         codes::MALFORMED_INPUT},
        // Index beyond the vertex count.
        {MakeTriangle(R"(,"extras":0)", {}, R"(,"indices":0)"), codes::MALFORMED_INPUT},
        // Non-finite node transform.
        {R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"scale":[1e308,1e308,1e308],)"
         R"("matrix":[1e308,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"children":[1]},{"scale":[1e308,1,1]}]})",
         codes::MALFORMED_INPUT},
        // Material index out of range (found by the import fuzzer): reported, never indexed.
        {MakeTriangle({}, {}, R"(,"material":5)"), codes::MALFORMED_INPUT},
        // A zero-filled accessor (no bufferView) is bounded like buffer data (review finding).
        {R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
         R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)"
         R"("accessors":[{"componentType":5126,"count":1000000000,"type":"VEC3"}]})",
         codes::MALFORMED_INPUT},
        // Nothing drawable.
        {R"({"asset":{"version":"2.0"}})", codes::LIMIT_EXCEEDED},
    };
    for (const Case& item : cases)
    {
        INFO(item.Text);
        SceneIr scene;
        DiagnosticLog log;
        CHECK(ReadGltf(item.Text, scene, log) == Status::Invalid);
        CHECK(HasCode(log, item.Code));
    }
}

TEST_CASE("glTF without scenes rejects a rootless cycle beside drawable roots", "[scene_cook][gltf]")
{
    std::string source = MakeTriangle();
    constexpr std::string_view SCENE_AND_NODES = R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)";
    const usize sceneOffset = source.find(SCENE_AND_NODES);
    REQUIRE(sceneOffset != std::string::npos);
    constexpr std::string_view VALID_NODES =
        R"("nodes":[{"children":[1]},{"mesh":0},{"mesh":0,"translation":[2,0,0]}],)";
    constexpr std::string_view CYCLIC_NODES =
        R"("nodes":[{"children":[1]},{"mesh":0},{"mesh":0,"translation":[2,0,0]},{"children":[4]},{"children":[3]}],)";
    source.replace(sceneOffset, SCENE_AND_NODES.size(), VALID_NODES);

    ScratchDirectory scratch;
    const std::string entry = scratch.GetPath("scene.gltf");
    WriteFile(entry, source);
    BestEffortResult valid;
    CookError error;
    REQUIRE(ImportGltfBestEffort(entry, {}, valid, error) == true);
    CHECK(valid.Summary.SourcePlacements == 2);
    CHECK(valid.Bundle.IsEmpty() == false);

    source.replace(sceneOffset, VALID_NODES.size(), CYCLIC_NODES);
    WriteFile(entry, source);
    for (const bool isDryRun : {true, false})
    {
        CAPTURE(isDryRun);
        BestEffortOptions options;
        options.IsDryRun = isDryRun;
        BestEffortResult result;
        CHECK(ImportGltfBestEffort(entry, options, result, error) == false);
        CHECK(error.Result == Status::Invalid);
        CHECK(error.Message.View().find("nodes[3]:") != std::string_view::npos);
        CHECK(error.Message.View().find("Re-export") != std::string_view::npos);
        CHECK(result.Bundle.IsEmpty() == true);
        REQUIRE(result.Report.IsEmpty() == false);
        const std::string_view report(reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize());
        CHECK(report.find(codes::MALFORMED_INPUT) != std::string_view::npos);
        CHECK(report.find("nodes[3]:") != std::string_view::npos);
        CHECK(report.find("Re-export") != std::string_view::npos);
    }

    EditorSceneRequest request;
    request.Operation = EditorSceneOperation::PreviewImport;
    request.Source = scratch.Path;
    AssetOptions previewOptions;
    previewOptions.SourceEntry = "scene.gltf";
    EditorSceneResult preview;
    AssetError previewError;
    CHECK(OperateEditorScene(request, previewOptions, preview, previewError) == false);
    CHECK(preview.Response.IsEmpty() == true);
    CHECK(previewError.Message.View() == error.Message.View());
}

TEST_CASE("glTF dependencies resolve inside the root and missing ones are reported", "[scene_cook][gltf]")
{
    const std::string escaping = R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
                                 R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)"
                                 R"("buffers":[{"byteLength":36,"uri":"../outside.bin"}],)"
                                 R"("bufferViews":[{"buffer":0,"byteLength":36}],)"
                                 R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}]})";
    SceneIr scene;
    DiagnosticLog log;
    CHECK(ReadGltf(escaping, scene, log) == Status::Invalid);
    CHECK(HasCode(log, codes::DEPENDENCY_UNREADABLE));

    // The same asset with a percent-encoded external buffer that does exist.
    std::string bytes(36, '\0');
    const float32 positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    std::memcpy(bytes.data(), positions, sizeof(positions));
    std::string external = escaping;
    external.replace(external.find("../outside.bin"), 14, "data%20dir/tri.bin");
    const MemorySourceFile files[] = {{"data dir/tri.bin", AsBytes(bytes)}};
    SceneIr resolved;
    DiagnosticLog resolvedLog;
    REQUIRE(ReadGltf(external, resolved, resolvedLog, files) == Status::Ok);
    REQUIRE(resolved.DataFiles.GetSize() == 1);
    CHECK(resolved.DataFiles[0].GetView() == "data dir/tri.bin");
    CHECK(resolved.Meshes[0].Positions[3] == 1.0F);

    // A shorter-than-declared buffer is malformed.
    const MemorySourceFile shortFiles[] = {{"data dir/tri.bin", AsBytes(std::string_view(bytes).substr(0, 20))}};
    SceneIr truncated;
    DiagnosticLog truncatedLog;
    CHECK(ReadGltf(external, truncated, truncatedLog, shortFiles) == Status::Invalid);
}

TEST_CASE("glTF accessors convert normalized and quantized components", "[scene_cook][gltf]")
{
    // int16 normalized positions: 32767 -> 1, -32768 -> -1 (clamped), 0 -> 0.
    // Bytes: (32767,0,0,pad) (0,-32768,0,pad) (0,0,32767,pad) with stride 8.
    const std::string buffer = "/38AAAAAAAAAAACAAAAAAAAAAAD/fwAA";
    const std::string text =
        std::string(R"({"asset":{"version":"2.0"},"extensionsRequired":["KHR_mesh_quantization"],)") +
        R"("extensionsUsed":["KHR_mesh_quantization"],"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)" +
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)" +
        R"("buffers":[{"byteLength":24,"uri":"data:application/gltf-buffer;base64,)" + buffer + R"("}],)" +
        R"("bufferViews":[{"buffer":0,"byteLength":24,"byteStride":8}],)" +
        R"("accessors":[{"bufferView":0,"componentType":5122,"normalized":true,"count":3,"type":"VEC3"}]})";
    SceneIr scene;
    DiagnosticLog log;
    REQUIRE(ReadGltf(text, scene, log) == Status::Ok);
    const IrMesh& mesh = scene.Meshes[0];
    CHECK(mesh.Positions[0] == 1.0F);
    CHECK(mesh.Positions[4] == -1.0F);
    CHECK(mesh.Positions[8] == 1.0F);
    CHECK(mesh.Indices.GetSize() == 3); // Non-indexed geometry gets an identity list.
}

TEST_CASE("glTF reading honours cancellation", "[scene_cook][gltf]")
{
    const Cancellation cancel{CancelImmediately, nullptr};
    SceneIr scene;
    DiagnosticLog log;
    CHECK(ReadGltf(MakeTriangle(), scene, log, {}, &cancel) == Status::Cancelled);
}

TEST_CASE("local smoke test: licensed glTF/GLB and OBJ collections import or explain why not",
          "[scene_cook][gltf][obj][licensed]")
{
    // LUDUS_GLTF_SCENES_DIR (for example glTF-Sample-Assets/Models) and
    // LUDUS_OBJ_SCENES_DIR (for example the McGuire Computer Graphics Archive) are
    // searched recursively for entry files; nothing is checked into the repository.
    bool hasCollection = false;
    for (const char* variable : {"LUDUS_GLTF_SCENES_DIR", "LUDUS_OBJ_SCENES_DIR"})
    {
        const char* directoryOrNull = std::getenv(variable);
        if (directoryOrNull == nullptr || IsDirectory(directoryOrNull) == false)
        {
            continue;
        }
        hasCollection = true;
        // The visitor is noexcept: it records allocation failure instead of throwing.
        struct SceneFiles final
        {
            ludus::foundation::Array<ludus::foundation::String> Paths;
            bool HasFailed = false;
        };
        SceneFiles sceneFiles;
        const ludus::test_support::DirectoryEntryVisitor collectEntry =
            [](const ludus::test_support::DirectoryEntry& entry, void* context) noexcept {
                const bool isScene = entry.Name.ends_with(".gltf") == true || entry.Name.ends_with(".glb") == true ||
                                     entry.Name.ends_with(".obj") == true;
                if (entry.IsRegularFile == false || isScene == false)
                {
                    return;
                }
                SceneFiles& files = *static_cast<SceneFiles*>(context);
                ludus::foundation::String path;
                if (path.TryAssign(entry.Path) != ludus::foundation::StringStatus::Ok ||
                    files.Paths.TryAdd(ludus::foundation::Move(path)) == false)
                {
                    files.HasFailed = true;
                }
            };
        REQUIRE(ludus::test_support::VisitDirectory(directoryOrNull,
                                                    ludus::test_support::DirectoryWalk::Recursive,
                                                    collectEntry,
                                                    &sceneFiles) == true);
        REQUIRE(sceneFiles.HasFailed == false);
        for (const ludus::foundation::String& path : sceneFiles.Paths)
        {
            const std::string file(path.GetView());
            INFO(file);
            BestEffortResult result;
            CookError error;
            const bool isImported = ImportSceneBestEffort(file, {}, result, error);
            // A failure must come with a report that says why (or be an I/O problem).
            CHECK((isImported == true || result.Report.IsEmpty() == false || error.Result == Status::IoError));
            if (isImported == true)
            {
                ludus::resources::SceneDefinition decoded;
                CHECK(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(),
                                                                result.Bundle.GetSize(),
                                                                decoded) == ludus::resources::Status::Ok);
            }
        }
    }
    if (hasCollection == false)
    {
        SKIP("set LUDUS_GLTF_SCENES_DIR and/or LUDUS_OBJ_SCENES_DIR to licensed scene collections");
    }
}

TEST_CASE("glTF preserves complete geometry beyond both former count ceilings", "[scene_cook][gltf]")
{
    constexpr usize VERTEX_COUNT = 2000001;
    constexpr usize INDEX_COUNT = VERTEX_COUNT * 3;
    constexpr usize VECTOR_BYTES = 3 * sizeof(float32);
    constexpr usize POSITION_BYTES = VERTEX_COUNT * VECTOR_BYTES;
    constexpr usize ATTRIBUTE_BYTES = POSITION_BYTES * 2;
    constexpr usize INDEX_BYTES = INDEX_COUNT * sizeof(uint32);
    ludus::foundation::Array<uint8> bytes;
    REQUIRE(bytes.TryResize(ATTRIBUTE_BYTES + INDEX_BYTES) == true);
    // Triangles in distinct parallel planes cannot be compacted into one triangle.
    // Authored normals keep vertices shared across repetitions of the index list.
    const auto writeFloat = [&bytes](usize offset, float32 value) {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        if (ludus::foundation::core::TryWriteLittleEndian<uint32>(bits, {bytes.GetData() + offset, sizeof(uint32)}) ==
            false)
        {
            FAIL("bounded attribute encoding failed");
        }
    };
    for (usize vertex = 0; vertex < VERTEX_COUNT; ++vertex)
    {
        const usize triangleIndex = vertex / 3;
        writeFloat(vertex * VECTOR_BYTES, vertex % 3 == 1 ? 1.0F : 0.0F);
        writeFloat(vertex * VECTOR_BYTES + sizeof(float32), vertex % 3 == 2 ? 1.0F : 0.0F);
        writeFloat(vertex * VECTOR_BYTES + 2 * sizeof(float32), static_cast<float32>(triangleIndex));
        writeFloat(POSITION_BYTES + vertex * VECTOR_BYTES, 0.0F);
        writeFloat(POSITION_BYTES + vertex * VECTOR_BYTES + sizeof(float32), 0.0F);
        writeFloat(POSITION_BYTES + vertex * VECTOR_BYTES + 2 * sizeof(float32), 1.0F);
    }
    for (usize i = 0; i < INDEX_COUNT; ++i)
    {
        if (ludus::foundation::core::TryWriteLittleEndian<uint32>(
                static_cast<uint32>(i % VERTEX_COUNT),
                {bytes.GetData() + ATTRIBUTE_BYTES + i * sizeof(uint32), sizeof(uint32)}) == false)
        {
            FAIL("bounded index encoding failed");
        }
    }
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("mesh.bin"), {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()});
    const std::string document =
        R"({"asset":{"version":"2.0"},"nodes":[{"mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2}]}],)"
        R"("buffers":[{"uri":"mesh.bin","byteLength":)" +
        std::to_string(bytes.GetSize()) + R"(}],"bufferViews":[{"buffer":0,"byteLength":)" +
        std::to_string(POSITION_BYTES) + R"(},{"buffer":0,"byteOffset":)" + std::to_string(POSITION_BYTES) +
        R"(,"byteLength":)" + std::to_string(POSITION_BYTES) + R"(},{"buffer":0,"byteOffset":)" +
        std::to_string(ATTRIBUTE_BYTES) + R"(,"byteLength":)" + std::to_string(INDEX_BYTES) +
        R"(}],"accessors":[{"bufferView":0,"componentType":5126,"count":)" + std::to_string(VERTEX_COUNT) +
        R"(,"type":"VEC3"},{"bufferView":1,"componentType":5126,"count":)" + std::to_string(VERTEX_COUNT) +
        R"(,"type":"VEC3"},{"bufferView":2,"componentType":5125,"count":)" + std::to_string(INDEX_COUNT) +
        R"(,"type":"SCALAR"}]})";
    const std::string entry = scratch.GetPath("scene.gltf");
    WriteFile(entry, document);
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(entry, {}, result, error) == true);
    CHECK(result.Summary.DroppedPlacements == 0);
    CHECK(result.Summary.CookedVertices == VERTEX_COUNT);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Meshes.GetSize() == 1);
    CHECK(decoded.Meshes[0].Positions.GetSize() == VERTEX_COUNT);
    CHECK(decoded.Meshes[0].Indices.GetSize() == INDEX_COUNT);
    CHECK(decoded.Meshes[0].Indices.GetLast() == VERTEX_COUNT - 1);
}
