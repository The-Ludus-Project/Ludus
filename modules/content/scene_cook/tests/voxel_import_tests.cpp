// Tests for the voxel asset importer (voxel-chunk-mesh-v1): the cooked LUSCN triangles are compared with the
// cell-by-cell CPU oracle of Ludus::ContentVoxel, the way the World viewport, Play and packages load them.

#include "import_test_support.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/resources/scene.h>

#include "importers/import_diagnostics.h"
#include "voxel_golden_corpus.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::scene_import_tests;
using namespace ludus::content::scene_cook;
using namespace ludus::content::voxel;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using ludus::foundation::math::Vector3;
using ludus::foundation::math::Vector3d;
namespace codes = ludus::content::scene_cook::importers::codes;
namespace math = ludus::foundation::math;
namespace resources = ludus::resources;

std::string_view GetReport(const BestEffortResult& result)
{
    return {reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize()};
}

bool ReportHasCode(const BestEffortResult& result, std::string_view code)
{
    return GetReport(result).find("\"code\": \"" + std::string(code) + "\"") != std::string_view::npos;
}

/// A voxel source document with four palette entries of distinct colors, the last one emissive.
std::string MakeSource(std::string_view size, std::string_view contents)
{
    return std::string(R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 0.25, "size": )") +
           std::string(size) + R"(, "palette": [
        {"baseColor": [200, 40, 30], "roughness": 0.8},
        {"baseColor": [30, 200, 40], "roughness": 0.6, "metallic": 1},
        {"baseColor": [30, 40, 200]},
        {"baseColor": [255, 220, 120], "emission": 50}], )" +
           std::string(contents) + "}";
}

/// Sparse cells on a 21 x 18 x 19 grid, so every axis crosses a chunk seam, written as "cells".
std::string MakeScatteredSource()
{
    std::string cells = R"("cells": [)";
    uint64 state = 0x0ddba11ULL;
    bool isFirst = true;
    for (int z = 0; z < 19; ++z)
    {
        for (int y = 0; y < 18; ++y)
        {
            for (int x = 0; x < 21; ++x)
            {
                state = state * 6364136223846793005ULL + 1442695040888963407ULL;
                const uint64 value = (state >> 33) % 100;
                if (value < 8)
                {
                    cells += (isFirst == true ? "[" : ", [") + std::to_string(x) + ", " + std::to_string(y) + ", " +
                             std::to_string(z) + ", " + std::to_string(1 + value % 4) + "]";
                    isFirst = false;
                }
            }
        }
    }
    return MakeSource("[21, 18, 19]", cells + "]");
}

resources::SceneDefinition Decode(const BestEffortResult& result)
{
    resources::SceneDefinition scene;
    REQUIRE(resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), scene) ==
            resources::Status::Ok);
    return scene;
}

BestEffortResult Import(std::string_view entry)
{
    BestEffortResult result;
    CookError error;
    const bool isImported = ImportSceneBestEffort(entry, {}, result, error);
    INFO(error.Message.View());
    INFO(GetReport(result));
    REQUIRE(isImported == true);
    CHECK(result.Format == SceneSourceFormat::Voxel);
    CHECK(result.Profile == VOXEL_CHUNK_MESH_PROFILE);
    return result;
}

float32 DecodeChannel(uint32 encoded)
{
    return math::DecodeSrgb(static_cast<float32>(static_cast<float64>(encoded) / 255.0));
}

/// Palette index whose base color is the material's reflectance.
uint32 FindPaletteIndex(const VoxelGrid& grid, const resources::SceneMaterial& material)
{
    for (usize i = 0; i < grid.Palette.GetSize(); ++i)
    {
        const VoxelMaterial& entry = grid.Palette[i];
        const Vector3 color{DecodeChannel(entry.Red), DecodeChannel(entry.Green), DecodeChannel(entry.Blue)};
        if (color == material.Reflectance)
        {
            return static_cast<uint32>(i + 1);
        }
    }
    FAIL("the cooked material matches no palette entry");
    return 0;
}

struct WorldTriangle final
{
    Vector3d A;
    Vector3d B;
    Vector3d C;
    Vector3 Normal;
    uint32 PaletteIndex = 0;
};

Vector3d ToDouble(Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

Array<WorldTriangle> CollectTriangles(const VoxelGrid& grid, const resources::SceneDefinition& scene)
{
    Array<WorldTriangle> triangles;
    for (const resources::SceneObject& object : scene.Objects)
    {
        const uint32 paletteIndex = FindPaletteIndex(grid, scene.Materials[object.Material]);
        const resources::SceneMesh& mesh = scene.Meshes[object.Mesh];
        for (usize i = 0; i < mesh.Indices.GetSize(); i += 3)
        {
            WorldTriangle triangle;
            triangle.A = ToDouble(math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i]]));
            triangle.B = ToDouble(math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i + 1]]));
            triangle.C = ToDouble(math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i + 2]]));
            triangle.Normal = mesh.Normals[mesh.Indices[i]];
            triangle.PaletteIndex = paletteIndex;
            REQUIRE(triangles.TryAdd(triangle) == true);
        }
    }
    return triangles;
}

VoxelFace GetFaceOfNormal(Vector3 normal)
{
    if (normal == Vector3{-1, 0, 0})
    {
        return VoxelFace::NegativeX;
    }
    if (normal == Vector3{1, 0, 0})
    {
        return VoxelFace::PositiveX;
    }
    if (normal == Vector3{0, -1, 0})
    {
        return VoxelFace::NegativeY;
    }
    if (normal == Vector3{0, 1, 0})
    {
        return VoxelFace::PositiveY;
    }
    if (normal == Vector3{0, 0, -1})
    {
        return VoxelFace::NegativeZ;
    }
    return normal == Vector3{0, 0, 1} ? VoxelFace::PositiveZ : VoxelFace::None;
}

/// Closest front-facing triangle: outward winding must make the first hit front-facing.
/// @param rayWorld Its MaxDistance is not used.
const WorldTriangle*
FindClosestOrNull(const Array<WorldTriangle>& triangles, const VoxelRay& rayWorld, float64& outDistance)
{
    const WorldTriangle* closestOrNull = nullptr;
    outDistance = std::numeric_limits<float64>::infinity();
    for (const WorldTriangle& triangle : triangles)
    {
        const Vector3d firstEdge = triangle.B - triangle.A;
        const Vector3d secondEdge = triangle.C - triangle.A;
        const Vector3d p = math::Cross(rayWorld.Direction, secondEdge);
        const float64 determinant = math::Dot(firstEdge, p);
        if (determinant <= 0.0)
        {
            continue;
        }
        const Vector3d s = rayWorld.Origin - triangle.A;
        const float64 u = math::Dot(s, p) / determinant;
        const Vector3d q = math::Cross(s, firstEdge);
        const float64 v = math::Dot(rayWorld.Direction, q) / determinant;
        const float64 distance = math::Dot(secondEdge, q) / determinant;
        if (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && distance >= 0.0 && distance < outDistance)
        {
            closestOrNull = &triangle;
            outDistance = distance;
        }
    }
    return closestOrNull;
}

/// Cast a fixed ray set at the cooked triangles in metres and at the cells; face, material and distance must match.
void RequireOracleAgreement(const VoxelGrid& grid, const resources::SceneDefinition& scene, int minimumHits)
{
    const Array<WorldTriangle> triangles = CollectTriangles(grid, scene);
    const float64 cellMetres = static_cast<float64>(grid.CellSizeMicrometres) / 1000000.0;
    uint64 state = 0xfeedULL;
    const auto getNext = [&state]() {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<float64>(state >> 11) / static_cast<float64>(uint64{1} << 53);
    };
    const Vector3d center{0.5 * grid.SizeX, 0.5 * grid.SizeY, 0.5 * grid.SizeZ};
    constexpr int RAY_COUNT = 2000;
    int hits = 0;
    for (int trial = 0; trial < RAY_COUNT; ++trial)
    {
        CAPTURE(trial);
        const Vector3d toOrigin{getNext() * 2.0 - 1.0, getNext() * 2.0 - 1.0, getNext() * 2.0 - 1.0};
        const Vector3d target{getNext() * grid.SizeX, getNext() * grid.SizeY, getNext() * grid.SizeZ};
        VoxelRay ray;
        ray.Origin = center + toOrigin * (60.0 / math::Length(toOrigin));
        ray.Direction = target - ray.Origin;
        ray.MaxDistance = 100.0;
        VoxelRayHit oracle;
        REQUIRE(RaycastVoxelCells(grid, ray, oracle) == VoxelStatus::Success);
        float64 distance = 0.0;
        VoxelRay rayWorld;
        rayWorld.Origin = ray.Origin * cellMetres;
        rayWorld.Direction = ray.Direction * cellMetres;
        const WorldTriangle* hitOrNull = FindClosestOrNull(triangles, rayWorld, distance);
        REQUIRE((hitOrNull != nullptr) == oracle.IsHit);
        if (hitOrNull != nullptr)
        {
            ++hits;
            REQUIRE(GetFaceOfNormal(hitOrNull->Normal) == oracle.EnteredFace);
            REQUIRE(hitOrNull->PaletteIndex == oracle.Material);
            // Cooked positions are binary32 metres.
            REQUIRE(distance == Catch::Approx(oracle.Distance).margin(1e-6));
        }
    }
    REQUIRE(hits >= minimumHits);
}
} // namespace

TEST_CASE("Voxel files are detected by content, then by extension", "[scene_cook][voxel]")
{
    const auto detect = [](std::string_view text, std::string_view name) {
        return DetectSceneSourceFormat(AsBytes(text), name);
    };
    CHECK(detect(std::string_view("VOX \x96\0\0\0", 8), "model.bin") == SceneSourceFormat::Voxel);
    CHECK(detect(R"({"format": "ludus.voxel-source", "version": 1})", "house.json") == SceneSourceFormat::Voxel);
    CHECK(detect("\xEF\xBB\xBF{\"version\": 1, \"format\": \"ludus.voxel-source\"}", "a") == SceneSourceFormat::Voxel);
    // A broken voxel source is reported as one, not as broken glTF.
    CHECK(detect(R"({"version": 1})", "House.LUVOX.JSON") == SceneSourceFormat::Voxel);
    CHECK(detect("", "model.vox") == SceneSourceFormat::Voxel);
    CHECK(detect(R"({"asset": {"version": "2.0"}})", "scene.gltf") == SceneSourceFormat::Gltf);
    CHECK(detect(R"({"format": "ludus.scene"})", "room.luscene.json") == SceneSourceFormat::LudusScene);
}

TEST_CASE("Cooked voxel triangles agree with the cell oracle on face, material and distance", "[scene_cook][voxel]")
{
    const ScratchDirectory directory;
    SECTION("Scattered cells across chunk seams")
    {
        const std::string text = MakeScatteredSource();
        WriteFile(directory.GetPath("scatter.luvox.json"), text);
        VoxelGrid grid;
        REQUIRE(TryParseVoxelSource(text, grid).IsSuccess() == true);
        RequireOracleAgreement(grid, Decode(Import(directory.GetPath("scatter.luvox.json"))), 800);
    }
    SECTION("The golden corpus as a MagicaVoxel file")
    {
        Array<uint8> bytes;
        REQUIRE(testing::TryBuildVoxelGoldenMagicaVoxel(bytes) == true);
        WriteFile(directory.GetPath("golden.vox"),
                  std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()));
        VoxelGrid grid;
        constexpr uint32 DECIMETRE_MICROMETRES = 100000;
        REQUIRE(TryImportMagicaVoxel(bytes.AsView(), DECIMETRE_MICROMETRES, grid).IsSuccess() == true);
        const BestEffortResult result = Import(directory.GetPath("golden.vox"));
        CHECK(ReportHasCode(result, codes::VOXEL_SCALE_ASSUMED) == true);
        CHECK(result.Summary.Warnings == 0);
        RequireOracleAgreement(grid, Decode(result), 1000);
    }
}

TEST_CASE("Voxel palette entries become ordinary scene materials", "[scene_cook][voxel]")
{
    const ScratchDirectory directory;
    const std::string entry = directory.GetPath("blocks.luvox.json");
    // A 17 x 4 x 4 bar of three materials across a chunk seam; entry 3 is unused, so it needs no slot.
    WriteFile(entry, MakeSource("[17, 4, 4]", R"("boxes": [
        {"minimum": [0, 0, 0], "maximum": [8, 4, 4], "material": 1},
        {"minimum": [8, 0, 0], "maximum": [16, 4, 4], "material": 2},
        {"minimum": [16, 0, 0], "maximum": [17, 4, 4], "material": 4}])"));
    const BestEffortResult result = Import(entry);
    CHECK(result.Summary.CookedMaterials == 3);
    CHECK(result.Summary.CookedMeshes == 3);
    CHECK(result.Summary.SourceAreaLights == 1);
    // 17 x 4 on four sides and two 4 x 4 ends: faces inside the bar are left out.
    constexpr usize EXPECTED_FACES = usize{4} * 17 * 4 + usize{2} * 4 * 4;
    CHECK(result.Summary.CookedIndices == EXPECTED_FACES * 6);
    CHECK(GetReport(result).find("\"faces\": 304") != std::string_view::npos);
    CHECK(GetReport(result).find("\"cell_size_micrometres\": 250000") != std::string_view::npos);
    CHECK(GetReport(result).find("\"chunks\": 2") != std::string_view::npos);

    const resources::SceneDefinition scene = Decode(result);
    VoxelGrid grid;
    REQUIRE(TryParseVoxelSource(ReadFileText(entry), grid).IsSuccess() == true);
    usize emitters = 0;
    for (const resources::SceneObject& object : scene.Objects)
    {
        const resources::SceneMaterial& material = scene.Materials[object.Material];
        const VoxelMaterial& source = grid.Palette[FindPaletteIndex(grid, material) - 1];
        CHECK(material.Metallic == static_cast<float32>(source.Metallic / 255.0));
        CHECK(material.Roughness == Catch::Approx(source.Roughness / 255.0));
        if (source.EmissionNits > 0.0F)
        {
            ++emitters;
            // The nits are a luminance (Rec. 709 weights), tinted by the base color.
            CHECK(0.2126F * material.Emission.X + 0.7152F * material.Emission.Y + 0.0722F * material.Emission.Z ==
                  Catch::Approx(source.EmissionNits));
            CHECK(material.Emission.X / material.Emission.Z ==
                  Catch::Approx(DecodeChannel(source.Red) / DecodeChannel(source.Blue)));
        }
        else
        {
            CHECK(material.Emission == Vector3{});
        }
    }
    CHECK(emitters == 1);
    float32 maximumX = 0.0F;
    for (const WorldTriangle& triangle : CollectTriangles(grid, scene))
    {
        maximumX = math::Max(maximumX, static_cast<float32>(triangle.A.X));
    }
    CHECK(maximumX == 4.25F);
}

TEST_CASE("Corners shared by two chunks cook to one vertex", "[scene_cook][voxel]")
{
    const ScratchDirectory directory;
    const std::string entry = directory.GetPath("slab.luvox.json");
    WriteFile(entry, MakeSource("[40, 1, 40]", R"("boxes": [
        {"minimum": [0, 0, 0], "maximum": [40, 1, 40], "material": 1}])"));
    const BestEffortResult result = Import(entry);
    // Two 40 x 40 sides with 41 x 41 corners and four 40 x 1 sides with 41 x 2.
    CHECK(result.Summary.CookedVertices == 2U * 41U * 41U + 4U * 41U * 2U);
}

TEST_CASE("Voxel import is deterministic and plans without cooking", "[scene_cook][voxel]")
{
    const ScratchDirectory directory;
    const std::string entry = directory.GetPath("scatter.luvox.json");
    WriteFile(entry, MakeScatteredSource());
    const BestEffortResult first = Import(entry);
    const BestEffortResult second = Import(entry);
    REQUIRE(first.Bundle.GetSize() == second.Bundle.GetSize());
    CHECK(std::memcmp(first.Bundle.GetData(), second.Bundle.GetData(), first.Bundle.GetSize()) == 0);
    CHECK(GetReport(first) == GetReport(second));
    REQUIRE(first.Inputs.GetSize() == 1);
    CHECK(first.Inputs[0].GetView() == "scatter.luvox.json");

    BestEffortOptions options;
    options.IsDryRun = true;
    BestEffortResult planned;
    CookError error;
    REQUIRE(ImportVoxelAsset(entry, options, planned, error) == true);
    CHECK(planned.Bundle.IsEmpty() == true);
    CHECK(planned.Summary.CookedIndices == first.Summary.CookedIndices);
}

TEST_CASE("Voxel import failures name the cause and the next step", "[scene_cook][voxel]")
{
    struct Failure final
    {
        std::string_view Name;
        std::string Text;
        std::string_view Code;
        std::string_view Message;
    };
    const Failure failures[] = {
        {"empty.luvox.json", MakeSource("[4, 4, 4]", R"("cells": [])"), codes::MALFORMED_INPUT, "add at least one"},
        {"unknown.luvox.json", MakeSource("[4, 4, 4]", R"("cubes": [])"), codes::MALFORMED_INPUT, "does not define"},
        {"material.luvox.json",
         MakeSource("[4, 4, 4]", R"("cells": [[0, 0, 0, 1], [1, 0, 0, 9]])"),
         codes::MALFORMED_INPUT,
         "out of range"},
        {"large.luvox.json", MakeSource("[4000, 4, 4]", R"("cells": [[0, 0, 0, 1]])"), {}, {}},
        {"short.vox", std::string("VOX \x96\0\0\0", 8), codes::MALFORMED_INPUT, "ends early"},
        {"version.vox", std::string("VOX \x01\0\0\0", 8), codes::UNSUPPORTED_FEATURE, "version is not supported"},
    };
    const ScratchDirectory directory;
    for (const Failure& failure : failures)
    {
        CAPTURE(failure.Name);
        WriteFile(directory.GetPath(failure.Name), failure.Text);
        BestEffortResult result;
        CookError error;
        CHECK(ImportSceneBestEffort(directory.GetPath(failure.Name), {}, result, error) == false);
        CHECK(error.Result == ludus::content::Status::Invalid);
        CHECK(result.Bundle.IsEmpty() == true);
        CHECK(result.Summary.Errors == 1);
        INFO(GetReport(result));
        if (failure.Code.empty() == false)
        {
            CHECK(ReportHasCode(result, failure.Code) == true);
            CHECK(GetReport(result).find(failure.Message) != std::string_view::npos);
        }
    }
}

TEST_CASE("Voxel import stops when it is cancelled", "[scene_cook][voxel]")
{
    const ScratchDirectory directory;
    const std::string entry = directory.GetPath("scatter.luvox.json");
    WriteFile(entry, MakeScatteredSource());
    Cancellation cancellation;
    cancellation.Requested = [](void*) noexcept { return true; };
    BestEffortResult result;
    CookError error;
    CHECK(ImportVoxelAsset(entry, {}, result, error, &cancellation) == false);
    CHECK(error.Result == ludus::content::Status::Cancelled);
}
