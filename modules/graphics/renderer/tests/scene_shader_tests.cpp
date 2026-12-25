#include "../src/internal/gpu_preview_ray.h"
#include "../src/internal/render_graph_ray_scene.h"

#include <cstring>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace internal = renderer::internal;
namespace rhi = ludus::graphics::rhi;
namespace
{
constexpr usize VERTICES = 4;
constexpr usize INDICES = 6;
constexpr usize MATERIALS = 2;
constexpr usize BUDGET = usize{1024} * 1024;
struct SceneFixture final
{
    StaticArray<math::Vector3, VERTICES> Positions{{{0, 0, .5F}, {1, 0, .5F}, {0, 1, .5F}, {1, 1, .5F}}};
    StaticArray<uint32, INDICES> Indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<uint32, MATERIALS> Slots{{0, 1}};
    StaticArray<uint32, MATERIALS> Bindings{{0, 1}};
    StaticArray<renderer::SceneShaderMaterial, MATERIALS> Materials{};
    renderer::RenderGraphMesh Mesh;
    renderer::RenderGraphItem Item;
    renderer::RenderGraphSceneDescription Scene;
    renderer::ReferenceCaptureDescription Camera;
    SceneFixture()
    {
        Mesh.Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Mesh.MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Mesh.MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Item.SourceId = 73;
        Materials[0].BaseColor = {1, 0, 0};
        Materials[1].BaseColor = {0, 1, 0};
        Materials[1].Emission = {2, 3, 4};
        Scene.Meshes = {&Mesh, 1};
        Scene.Items = {&Item, 1};
        Scene.Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        Scene.HasMaterialInterface = true;
        Camera.OrthographicCamera = true;
        Camera.Width = 16;
        Camera.Height = 16;
    }
};
} // namespace
TEST_CASE("Shared scene alpha masks reach oracle coverage and GPU opacity partitioning", "[scene-shader][opacity]")
{
    SceneFixture fixture;
    constexpr usize TEXEL_BYTES = 4;
    StaticArray<uint8, TEXEL_BYTES> texel{{255, 255, 255, 64}};
    fixture.Materials[0].IsAlphaMasked = true;
    fixture.Materials[0].AlphaCutoff = .5F;
    fixture.Materials[0]
        .ColorTexture = {texel.GetData(), texel.GetSize(), texel.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Srgb};
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->Scene.Instances.GetSize() == MATERIALS);
    const internal::ReferenceInstance& instance = job->Scene.Instances[0];
    CHECK(instance.Surface->Alpha == renderer::MaterialAlpha::Masked);
    CHECK(instance.Surface->AlphaCutoff == .5F);
    CHECK(internal::ReferenceOpacity(instance, {}) == false);
    CHECK(job->Scene.Instances[1].Surface->Alpha == renderer::MaterialAlpha::Opaque);
    StaticArray<math::Vector4, MATERIALS> order{};
    internal::PackGpuPreviewRayOrder(job->Scene, true, order.GetData());
    uint32 opaqueCount = 0;
    std::memcpy(&opaqueCount, &order[0].Y, sizeof(opaqueCount));
    CHECK(opaqueCount == 1);
    job.Reset();
    texel[3] = 255;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(internal::ReferenceOpacity(job->Scene.Instances[0], {}) == true);
    CHECK(internal::ReferenceOpacity(job->Scene.Instances[0], {}, .25F) == false);
    job.Reset();
    fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->Scene.Instances[0].Surface->Alpha == renderer::MaterialAlpha::Opaque);
    CHECK(internal::ReferenceOpacity(job->Scene.Instances[0], {}, .25F) == true);
    job.Reset();
    fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_ALL;
    fixture.Materials[0].AlphaCutoff = 2;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(job.Get() == nullptr);
}

TEST_CASE("Graph ray jobs initialize their random key from the requested seed", "[scene-shader][random]")
{
    SceneFixture fixture;
    internal::ReferenceMeshData mesh;
    for (const math::Vector3 position : fixture.Positions)
    {
        REQUIRE(mesh.Positions.TryAdd(position) == true);
    }
    for (const uint32 index : fixture.Indices)
    {
        REQUIRE(mesh.Indices.TryAdd(index) == true);
    }
    const internal::GraphRaySceneInput input{&mesh, {}, {1, 1, 1}, 1};
    constexpr uint64 SEED_COUNT = 2;
    uint64 previousKey = 0;
    for (uint64 seed = 0; seed < SEED_COUNT; ++seed)
    {
        fixture.Camera.Seed = seed;
        math::RandomKey expectedKey;
        REQUIRE(math::TryMakeRandomKey(seed, internal::REFERENCE_RANDOM_DOMAIN, expectedKey) ==
                math::MathStatus::Success);
        core::UniquePtr<internal::ReferenceJob> job;
        REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
                rhi::RasterStatus::Ready);
        CHECK(job->Key.Value == expectedKey.Value);
        job.Reset();
        REQUIRE(internal::BuildGraphRayScene({&input, 1}, fixture.Camera, BUDGET, job) == rhi::RasterStatus::Ready);
        CHECK(job->Key.Value == expectedKey.Value);
        if (seed != 0)
        {
            CHECK(expectedKey.Value != previousKey);
        }
        previousKey = expectedKey.Value;
    }
}
TEST_CASE("Scene shader triangles resolve independent mesh slots and instance overrides", "[scene-shader]")
{
    SceneFixture fixture;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->Scene.Triangles.GetSize() == 2);
    CHECK(job->Scene.Triangles[0].ShaderMaterial == 0);
    CHECK(job->Scene.Triangles[1].ShaderMaterial == 1);
    CHECK(job->Scene.Triangles[1].Primitive == 1);
    CHECK(job->Scene.Triangles[1].ShaderSourceId == 73);
    REQUIRE(job->ShaderEmitters.GetSize() == 1);
    CHECK(job->ShaderEmitters[0].Z == .5F);
    CHECK(job->Scene.Emitters.GetSize() == 1);
    CHECK(job->FlatSurfaces[1].Emission.Y == 3);
    job.Reset();
    StaticArray<uint32, MATERIALS> overrides{{1, renderer::INHERIT_SCENE_MATERIAL}};
    fixture.Item.MaterialOverrides = {overrides.GetData(), overrides.GetSize()};
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->Scene.Triangles[0].ShaderMaterial == 1);
    CHECK(job->Scene.Triangles[1].ShaderMaterial == 1);
}
TEST_CASE("Ray scenes reject cliff projection only when consuming materials", "[scene-shader][cliff]")
{
    SceneFixture fixture;
    fixture.Materials[1].CliffRepeatMetres = 8;
    core::UniquePtr<internal::ReferenceJob> job;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::Unsupported);
    fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) == rhi::RasterStatus::Ready);
}

TEST_CASE("Ray scenes reject layered terrain only when consuming materials", "[scene-shader][terrain-layers]")
{
    SceneFixture fixture;
    constexpr StaticArray<uint8, 4> TEXEL{};
    fixture.Materials[1].TerrainControl.Bytes = TEXEL.GetData();
    core::UniquePtr<internal::ReferenceJob> job;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::Unsupported);
    fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) == rhi::RasterStatus::Ready);
}

TEST_CASE("Display-only glow is absent from ray surfaces and emitter selection", "[scene-shader]")
{
    SceneFixture fixture;
    fixture.Materials[1].IsEmissionDisplayOnly = true;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->Scene.Triangles.GetSize() == 2);
    CHECK(job->Scene.Triangles[1].ShaderMaterial == 1);
    CHECK(job->FlatSurfaces[1].Emission == math::Vector3{});
    CHECK(job->FlatSurfaces[1].HasEmissionMap == false);
    CHECK(job->Scene.Emitters.IsEmpty() == true);
    CHECK(job->ShaderEmitters.IsEmpty() == true);
    CHECK(job->ShaderEmitterBounds.IsEmpty() == true);
}

TEST_CASE("Missing materials use neutral default while broken bindings require explicit diagnostic admission",
          "[scene-shader]")
{
    SceneFixture fixture;
    fixture.Bindings[0] = renderer::DEFAULT_SCENE_MATERIAL;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->FlatSurfaces[0].Bsdf.BaseColor.X == .5F);
    CHECK(job->FlatSurfaces[0].Bsdf.Roughness == 1);
    CHECK(job->FlatSurfaces[0].Emission.X == 0);
    CHECK(job->Scene.Triangles[0].ShaderMaterialKind == LUDUS_SCENE_MATERIAL_KIND_DEFAULT);
    job.Reset();
    fixture.Bindings[0] = 37;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(job.Get() == nullptr);
    fixture.Scene.AreErrorsAllowed = true;
    fixture.Bindings[1] = 38;
    renderer::SceneShaderDiagnostics diagnostics;
    fixture.Scene.DiagnosticsOrNull = &diagnostics;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->FlatSurfaces[0].Bsdf.BaseColor.X == 1);
    CHECK(job->FlatSurfaces[0].Bsdf.BaseColor.Y == 0);
    CHECK(job->FlatSurfaces[0].Bsdf.BaseColor.Z == 1);
    CHECK(job->FlatSurfaces[0].Emission.X == 0);
    CHECK(job->Scene.Triangles[0].ShaderMaterialKind == LUDUS_SCENE_MATERIAL_KIND_ERROR);
    CHECK(diagnostics.ErrorBindings == 2);
    CHECK(diagnostics.ErrorMaterial == 37);
    CHECK(diagnostics.ErrorSourceId == fixture.Item.SourceId);
}
TEST_CASE("Scene materials retain texture bytes and analytic lights without geometry", "[scene-shader]")
{
    SceneFixture fixture;
    StaticArray<uint8, 4> pixels{{255, 0, 0, 255}};
    fixture.Materials[0].ColorTexture = {pixels.GetData(), pixels.GetSize(), 4, 1, 1, rhi::RasterFormat::Rgba8Srgb};
    StaticArray<renderer::DirectLight, 3> lights{};
    lights[0].SourceId = 1;
    lights[0].Kind = renderer::LightKind::Point;
    lights[1].SourceId = 2;
    lights[1].Kind = renderer::LightKind::Directional;
    lights[2].SourceId = 3;
    lights[2].Kind = renderer::LightKind::Spot;
    fixture.Scene.Inputs.Lights = {lights.GetData(), lights.GetSize()};
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->Description.LightCount == 3);
    CHECK(job->Lights[0].Kind == renderer::LightKind::Point);
    CHECK(job->Lights[1].Kind == renderer::LightKind::Directional);
    CHECK(job->Lights[2].Kind == renderer::LightKind::Spot);
    CHECK(job->Scene.Instances[0].Texture.Bytes != pixels.GetData());
    pixels[0] = 0;
    CHECK(job->Scene.Instances[0].Texture.Bytes[0] == 255);
}
TEST_CASE("Panel luminaires are admitted with orthonormal frames in source order", "[scene-shader][luminaire]")
{
    StaticArray<renderer::PanelLuminaire, 2> luminaires{};
    luminaires[0].SourceId = 9;
    // A skewed, unnormalized frame: admission keeps the tangent's direction and makes the bitangent perpendicular.
    luminaires[0].TangentWorld = {2, 0, 0};
    luminaires[0].BitangentWorld = {1, 0, 3};
    luminaires[1].SourceId = 4;
    renderer::PanelLuminaireSelection selection;
    REQUIRE(renderer::NormalizePanelLuminaires(luminaires.GetData(), luminaires.GetSize(), selection) ==
            rhi::RasterStatus::Ready);
    REQUIRE(selection.Count == 2);
    CHECK(selection.Luminaires[0].SourceId == 4);
    const renderer::PanelLuminaire& skewed = selection.Luminaires[1];
    CHECK(skewed.TangentWorld.X == Catch::Approx(1));
    CHECK(skewed.BitangentWorld.X == Catch::Approx(0).margin(1e-6));
    CHECK(skewed.BitangentWorld.Z == Catch::Approx(1));
    // The panel emits along cross(tangent, bitangent) = -Y.
    CHECK(math::Cross(skewed.TangentWorld, skewed.BitangentWorld).Y == Catch::Approx(-1));

    const renderer::PanelLuminaireSelection before = selection;
    const auto rejects = [&](const renderer::PanelLuminaire& luminaire) {
        renderer::PanelLuminaireSelection output = before;
        const rhi::RasterStatus status = renderer::NormalizePanelLuminaires(&luminaire, 1, output);
        // Failure preserves the output.
        CHECK(output.Count == before.Count);
        return status == rhi::RasterStatus::InvalidDescription;
    };
    renderer::PanelLuminaire invalid;
    CHECK(rejects(invalid) == true); // Zero source identity.
    invalid.SourceId = 1;
    invalid.BitangentWorld = {3, 0, 0};
    CHECK(rejects(invalid) == true); // Parallel frame.
    invalid = {};
    invalid.SourceId = 1;
    invalid.HalfExtentWorld = 0;
    CHECK(rejects(invalid) == true);
    invalid = {};
    invalid.SourceId = 1;
    invalid.BeamSpread = -0.1F; // Negative spread could focus the beams into a caustic.
    CHECK(rejects(invalid) == true);
    invalid = {};
    invalid.SourceId = 1;
    invalid.BeamWidth = 0;
    CHECK(rejects(invalid) == true);
    const StaticArray<renderer::PanelLuminaire, 2> duplicates{{luminaires[1], luminaires[1]}};
    renderer::PanelLuminaireSelection output;
    CHECK(renderer::NormalizePanelLuminaires(duplicates.GetData(), duplicates.GetSize(), output) ==
          rhi::RasterStatus::InvalidDescription);
    StaticArray<renderer::PanelLuminaire, renderer::MAX_PANEL_LUMINAIRES + 1> many{};
    CHECK(renderer::NormalizePanelLuminaires(many.GetData(), many.GetSize(), output) ==
          rhi::RasterStatus::CapacityExceeded);
    CHECK(renderer::NormalizePanelLuminaires(nullptr, 1, output) == rhi::RasterStatus::InvalidDescription);
}
TEST_CASE("Ray scene jobs carry panel luminaires only with the lights scene data", "[scene-shader][luminaire]")
{
    SceneFixture fixture;
    renderer::PanelLuminaire luminaire;
    luminaire.SourceId = 5;
    luminaire.CenterWorld = {0, 2, 0};
    fixture.Scene.Inputs.Luminaires = {&luminaire, 1};
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->LuminaireCount == 1);
    CHECK(job->Luminaires[0].SourceId == 5);
    CHECK(job->Luminaires[0].CenterWorld.Y == 2);
    job.Reset();
    fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->LuminaireCount == 0);
    job.Reset();
    fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_ALL;
    luminaire.BeamTwist = -1;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(job.Get() == nullptr);
}
TEST_CASE("Emitter construction skips collapsed faces and computes transformed area", "[scene-shader]")
{
    SceneFixture fixture;
    fixture.Indices[0] = fixture.Indices[1];
    fixture.Item.MeshToWorld.Columns[0].X = 2;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->Scene.Triangles.GetSize() == 1);
    CHECK(job->Scene.Triangles[0].Primitive == 1);
    CHECK(job->ShaderEmitters[0].Z == 1);
    job.Reset();
    fixture.Item.MeshToWorld.Columns[0].X = -2;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->Scene.Triangles[0].GeometricNormal.Z == 1);
    CHECK(job->ShaderEmitters[0].Z == 1);
    job.Reset();
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, 1, job) ==
          rhi::RasterStatus::CapacityExceeded);
    CHECK(job.Get() == nullptr);
    fixture.Mesh.MaterialSlots = {fixture.Slots.GetData(), 1};
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::InvalidDescription);
}

TEST_CASE("Frozen scenes hold each distinct texture once in the packed texel layout", "[scene-shader][texels]")
{
    // A graph ray scene's texels upload in place from the frozen scene, so the freeze writes tight RGBA8 rows from a
    // float4 word boundary and charges a texture shared by several materials once.
    constexpr uint32 TEXTURE_WIDTH = 3;
    constexpr uint32 TEXTURE_HEIGHT = 2;
    constexpr usize CHANNELS = 4;
    constexpr usize ROW_PADDING = 4;
    constexpr usize ROW_PITCH = TEXTURE_WIDTH * CHANNELS + ROW_PADDING;
    constexpr usize PADDED_BYTES = ROW_PITCH * TEXTURE_HEIGHT;
    constexpr usize TEXTURE_WORDS = (usize{TEXTURE_WIDTH} * TEXTURE_HEIGHT + CHANNELS - 1) / CHANNELS;
    constexpr uint8 PADDING_BYTE = 0xEE;
    StaticArray<uint8, PADDED_BYTES> rows{};
    for (usize y = 0; y < TEXTURE_HEIGHT; ++y)
    {
        for (usize byte = 0; byte < ROW_PITCH; ++byte)
        {
            rows[y * ROW_PITCH + byte] =
                byte < TEXTURE_WIDTH * CHANNELS ? static_cast<uint8>(y * ROW_PITCH + byte + 1) : PADDING_BYTE;
        }
    }
    const rhi::TextureCpuContent shared{rows.GetData(),
                                        rows.GetSize(),
                                        ROW_PITCH,
                                        TEXTURE_WIDTH,
                                        TEXTURE_HEIGHT,
                                        rhi::RasterFormat::Rgba8Srgb};
    StaticArray<uint8, CHANNELS> other{{9, 8, 7, 6}};
    SceneFixture fixture;
    renderer::SceneShaderDiagnostics diagnostics;
    fixture.Scene.DiagnosticsOrNull = &diagnostics;
    fixture.Materials[0].ColorTexture = shared;
    fixture.Materials[1].ColorTexture = shared;
    fixture.Materials[1]
        .SurfaceTexture = {other.GetData(), other.GetSize(), CHANNELS, 1, 1, rhi::RasterFormat::Rgba8Unorm};
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->ShaderTexelWords.GetSize() == TEXTURE_WORDS + 1);
    const uint8* words = reinterpret_cast<const uint8*>(job->ShaderTexelWords.GetData());
    const rhi::TextureCpuContent& first = job->Scene.Instances[0].Texture;
    const rhi::TextureCpuContent& second = job->Scene.Instances[1].Texture;
    CHECK(first.Bytes == words);
    CHECK(second.Bytes == first.Bytes);
    CHECK(first.RowPitch == TEXTURE_WIDTH * CHANNELS);
    CHECK(first.Size == usize{TEXTURE_WIDTH} * TEXTURE_HEIGHT * CHANNELS);
    CHECK(first.Format == rhi::RasterFormat::Rgba8Srgb);
    for (usize y = 0; y < TEXTURE_HEIGHT; ++y)
    {
        for (usize byte = 0; byte < TEXTURE_WIDTH * CHANNELS; ++byte)
        {
            CAPTURE(y, byte);
            CHECK(first.Bytes[y * first.RowPitch + byte] == rows[y * ROW_PITCH + byte]);
        }
    }
    const rhi::TextureCpuContent& surface = job->Scene.Instances[1].SurfaceMap;
    CHECK(surface.Bytes == words + TEXTURE_WORDS * sizeof(math::Vector4));
    CHECK(surface.Bytes[0] == other[0]);
    CHECK(surface.Bytes[CHANNELS - 1] == other[CHANNELS - 1]);
    rows[0] = 0;
    CHECK(first.Bytes[0] == 1);

    // The admission estimate charges the shared texture once: one budget word short of it refuses the scene.
    const usize sharedBytes = job->Info.CpuBytes;
    fixture.Materials[1].ColorTexture = {};
    job.Reset();
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->Info.CpuBytes == sharedBytes);
    job.Reset();
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, sharedBytes - 1, job) ==
            rhi::RasterStatus::CapacityExceeded);
    CHECK(diagnostics.ExceededBudget == renderer::SceneMemoryBudget::CpuScene);
    CHECK(diagnostics.RequiredBytes == sharedBytes);
}
TEST_CASE("Ray scene admission reports required and available CPU bytes and clears stale diagnostics", "[scene-shader]")
{
    SceneFixture fixture;
    renderer::SceneShaderDiagnostics diagnostics;
    fixture.Scene.DiagnosticsOrNull = &diagnostics;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, 1, job) ==
            rhi::RasterStatus::CapacityExceeded);
    CHECK(job.Get() == nullptr);
    CHECK(diagnostics.ExceededBudget == renderer::SceneMemoryBudget::CpuScene);
    CHECK(diagnostics.RequiredBytes > sizeof(internal::ReferenceTriangle) * 2);
    CHECK(diagnostics.AvailableBytes == 1);
    const usize requiredBytes = static_cast<usize>(diagnostics.RequiredBytes);
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, requiredBytes - 1, job) ==
            rhi::RasterStatus::CapacityExceeded);
    CHECK(diagnostics.RequiredBytes == requiredBytes);
    CHECK(diagnostics.AvailableBytes == requiredBytes - 1);
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, requiredBytes, job) ==
            rhi::RasterStatus::Ready);
    CHECK(diagnostics.ExceededBudget == renderer::SceneMemoryBudget::None);
    CHECK(diagnostics.RequiredBytes == 0);
    CHECK(diagnostics.AvailableBytes == 0);
    CHECK(job->Scene.Triangles.GetSize() == 2);
}

TEST_CASE("Ray CPU byte estimation rejects overflow before reading triangle indices", "[scene-shader]")
{
    SceneFixture fixture;
    constexpr usize CORNERS_PER_TRIANGLE = 3;
    fixture.Mesh.Geometry.IndexCount = (~usize{0} / CORNERS_PER_TRIANGLE) * CORNERS_PER_TRIANGLE;
    fixture.Mesh.MaterialSlots = {};
    core::UniquePtr<internal::ReferenceJob> job;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::CapacityExceeded);
    CHECK(job.Get() == nullptr);
}

TEST_CASE("Unassigned higher mesh slots retain defaults and expose candidate diagnostics", "[scene-shader]")
{
    SceneFixture fixture;
    fixture.Mesh.MaterialBindings = {};
    fixture.Slots[1] = 3;
    renderer::SceneShaderDiagnostics diagnostics;
    fixture.Scene.DiagnosticsOrNull = &diagnostics;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->Scene.Triangles.GetSize() == 2);
    CHECK(job->Scene.Triangles[1].ShaderSlot == 3);
    CHECK(job->Scene.Triangles[1].ShaderMaterialKind == LUDUS_SCENE_MATERIAL_KIND_DEFAULT);
    CHECK(diagnostics.DefaultBindings == 2);
    CHECK(diagnostics.ErrorBindings == 0);
    CHECK(job->ShaderEmitters.GetSize() == 0);
}
TEST_CASE("HDR environments are copied and mesh power resolves using placed area", "[scene-shader]")
{
    SceneFixture fixture;
    math::Vector3 pixel{1, 2, 3};
    fixture.Scene.Inputs.Environment = {1, 1, 1};
    fixture.Scene.Inputs.EnvironmentWidth = 1;
    fixture.Scene.Inputs.EnvironmentHeight = 1;
    fixture.Scene.Inputs.EnvironmentPixels = {&pixel, 1};
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->EnvironmentOrNull != nullptr);
    CHECK(job->EnvironmentOrNull->Pixels[0].Y == 2);
    pixel.Y = 0;
    CHECK(job->EnvironmentOrNull->Pixels[0].Y == 2);
    math::Vector3 emission;
    REQUIRE(renderer::ResolveMeshEmissionPower({1, 1, 1}, static_cast<float32>(math::kPi), 1, false, emission) ==
            rhi::RasterStatus::Ready);
    CHECK(math::Abs(emission.X - 1) < 1e-6F);
    REQUIRE(renderer::ResolveMeshEmissionPower({1, 1, 1}, static_cast<float32>(math::kPi), 1, true, emission) ==
            rhi::RasterStatus::Ready);
    CHECK(math::Abs(emission.X - .5F) < 1e-6F);
    CHECK(renderer::ResolveMeshEmissionPower({1, 1, 1}, 1, 0, false, emission) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(math::Abs(emission.X - .5F) < 1e-6F);
}

TEST_CASE("Factored HDR peaks use the environment bound in shared reference scene preparation",
          "[scene-shader][environment]")
{
    SceneFixture fixture;
    math::Vector3 pixel{7872, 1, 2};
    fixture.Scene.Inputs.Environment = {16, 16, 16};
    fixture.Scene.Inputs.EnvironmentWidth = 1;
    fixture.Scene.Inputs.EnvironmentHeight = 1;
    fixture.Scene.Inputs.EnvironmentPixels = {&pixel, 1};
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->EnvironmentOrNull != nullptr);
    CHECK(job->EnvironmentOrNull->Pixels[0].X == 125952);
    CHECK(job->EnvironmentOrNull->Pixels[0].Y == 16);
    CHECK(job->EnvironmentOrNull->Pixels[0].Z == 32);
    job.Reset();
    pixel.X = renderer::MAX_ENVIRONMENT_RADIANCE;
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(job.Get() == nullptr);
}

TEST_CASE("Scene bundle selection retains geometry and omits unrequested resources", "[scene-shader][bundle]")
{
    SceneFixture fixture;
    StaticArray<uint8, 4> pixels{{255, 0, 0, 255}};
    fixture.Materials[0].ColorTexture = {pixels.GetData(), pixels.GetSize(), 4, 1, 1, rhi::RasterFormat::Rgba8Srgb};
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Kind = renderer::LightKind::Point;
    fixture.Scene.Inputs.Lights = {&light, 1};
    fixture.Scene.Inputs.Environment = {1, 1, 1};
    core::UniquePtr<internal::ReferenceJob> job;
    SECTION("Geometry only ignores invalid material and light inputs")
    {
        fixture.Materials[0].HasError = true;
        fixture.Bindings[0] = 37;
        light.SourceId = 0;
        fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY;
        REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
                rhi::RasterStatus::Ready);
        CHECK(job->Scene.Triangles.GetSize() == 2);
        CHECK(job->Scene.Triangles[1].Primitive == 1);
        CHECK(job->FlatSurfaces[0].HasTexture == false);
        CHECK(job->Description.LightCount == 0);
        CHECK(job->Scene.Emitters.GetSize() == 0);
        CHECK(job->Description.Environment.X == 0);
        CHECK(job->SceneData == ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY);
    }
    SECTION("Materials include texture and emission but no light sampling resources")
    {
        fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY |
                                  ::ludus::content::render_graph_format::SCENE_DATA_MATERIALS;
        REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
                rhi::RasterStatus::Ready);
        CHECK(job->FlatSurfaces[0].HasTexture == true);
        CHECK(job->FlatSurfaces[1].Emission.Y == 3);
        CHECK(job->Description.LightCount == 0);
        CHECK(job->Scene.Emitters.GetSize() == 0);
        CHECK(job->Description.Environment.X == 0);
    }
    SECTION("Lights retain emission dependencies without surface maps")
    {
        fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY |
                                  ::ludus::content::render_graph_format::SCENE_DATA_LIGHTS;
        REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
                rhi::RasterStatus::Ready);
        CHECK(job->FlatSurfaces[0].HasTexture == false);
        CHECK(job->FlatSurfaces[1].Bsdf.BaseColor.Y == 0);
        CHECK(job->FlatSurfaces[1].Emission.Y == 3);
        CHECK(job->Description.LightCount == 1);
        CHECK(job->Scene.Emitters.GetSize() == 1);
        CHECK(job->Description.Environment.X == 1);
    }
    SECTION("Invalid selection preserves the output")
    {
        fixture.Scene.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_MATERIALS;
        CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
              rhi::RasterStatus::InvalidDescription);
        CHECK(job.Get() == nullptr);
    }
}

TEST_CASE("Ray passes built from one extraction pack triangles in identical order", "[scene-shader][compute-split]")
{
    // Each ray pass builds its own job from the same extraction, possibly with different scene data,
    // seed and target size. A packed triangle index written by one pass must name the same triangle
    // in every other pass (compute ray-tracing phase C0).
    constexpr usize ITEM_COUNT = 3;
    constexpr usize CORNERS_PER_TRIANGLE = 3;
    SceneFixture fixture;
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items{};
    for (usize i = 0; i < ITEM_COUNT; ++i)
    {
        items[i].SourceId = 73 + i;
    }
    // Listed out of spatial order so the BVH permutes triangles away from packed order.
    items[0].MeshToWorld.Translation.X = 2;
    items[1].MeshToWorld.Translation.X = -2;
    fixture.Scene.Items = {items.GetData(), items.GetSize()};
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Kind = renderer::LightKind::Point;
    fixture.Scene.Inputs.Lights = {&light, 1};
    core::UniquePtr<internal::ReferenceJob> reference;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, reference) ==
            rhi::RasterStatus::Ready);
    const internal::ReferenceSceneData& expected = reference->Scene;
    REQUIRE(expected.Triangles.GetSize() == ITEM_COUNT * (INDICES / CORNERS_PER_TRIANGLE));
    bool isPermuted = false;
    for (usize i = 0; i < expected.Order.GetSize(); ++i)
    {
        isPermuted = isPermuted == true || expected.Order[i] != i;
    }
    CHECK(isPermuted == true);
    constexpr usize VARIANT_COUNT = 3;
    const StaticArray<uint32, VARIANT_COUNT> sceneData{{::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY,
                                                        ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY |
                                                            ::ludus::content::render_graph_format::SCENE_DATA_LIGHTS,
                                                        ::ludus::content::render_graph_format::SCENE_DATA_ALL}};
    for (usize variant = 0; variant < VARIANT_COUNT; ++variant)
    {
        renderer::RenderGraphSceneDescription scene = fixture.Scene;
        scene.SceneData = sceneData[variant];
        renderer::ReferenceCaptureDescription camera = fixture.Camera;
        camera.Seed = variant + 1;
        camera.Width = fixture.Camera.Width * static_cast<uint32>(variant + 1);
        core::UniquePtr<internal::ReferenceJob> job;
        REQUIRE(internal::BuildMaterialGraphRayScene(scene, camera, BUDGET, job) == rhi::RasterStatus::Ready);
        const internal::ReferenceSceneData& actual = job->Scene;
        CAPTURE(variant);
        REQUIRE(actual.Triangles.GetSize() == expected.Triangles.GetSize());
        REQUIRE(actual.Order.GetSize() == expected.Order.GetSize());
        for (usize i = 0; i < expected.Triangles.GetSize(); ++i)
        {
            CAPTURE(i);
            CHECK(actual.Triangles[i].ShaderInstance == expected.Triangles[i].ShaderInstance);
            CHECK(actual.Triangles[i].Instance == expected.Triangles[i].Instance);
            CHECK(actual.Triangles[i].Primitive == expected.Triangles[i].Primitive);
            for (usize corner = 0; corner < CORNERS_PER_TRIANGLE; ++corner)
            {
                CHECK(actual.Triangles[i].Positions[corner].X == expected.Triangles[i].Positions[corner].X);
                CHECK(actual.Triangles[i].Positions[corner].Y == expected.Triangles[i].Positions[corner].Y);
                CHECK(actual.Triangles[i].Positions[corner].Z == expected.Triangles[i].Positions[corner].Z);
            }
            CHECK(actual.Order[i] == expected.Order[i]);
        }
    }
}

TEST_CASE("GPU opacity partition order preserves original triangle identities and CPU BVH order",
          "[scene-shader][opacity]")
{
    constexpr usize TRIANGLE_COUNT = 6;
    constexpr usize PARTITION_SIZE = TRIANGLE_COUNT / 2;
    internal::ReferenceSceneData scene;
    StaticArray<internal::ReferenceSurfaceData, MATERIALS> surfaces{};
    surfaces[0].Alpha = renderer::MaterialAlpha::Opaque;
    surfaces[1].Alpha = renderer::MaterialAlpha::Masked;
    REQUIRE(scene.Instances.TryResize(MATERIALS) == true);
    REQUIRE(scene.Triangles.TryResize(TRIANGLE_COUNT) == true);
    REQUIRE(scene.Order.TryResize(TRIANGLE_COUNT) == true);
    for (usize i = 0; i < MATERIALS; ++i)
    {
        scene.Instances[i].Surface = &surfaces[i];
    }
    const StaticArray<uint32, TRIANGLE_COUNT> original{{5, 0, 4, 1, 3, 2}};
    const StaticArray<uint32, TRIANGLE_COUNT> expected{{0, 4, 2, 5, 1, 3}};
    for (usize i = 0; i < TRIANGLE_COUNT; ++i)
    {
        scene.Triangles[i].Instance = static_cast<uint32>(i % MATERIALS);
        scene.Order[i] = original[i];
    }
    StaticArray<math::Vector4, TRIANGLE_COUNT> packed{};
    internal::PackGpuPreviewRayOrder(scene, true, packed.GetData());
    for (usize i = 0; i < TRIANGLE_COUNT; ++i)
    {
        uint32 actual = 0;
        std::memcpy(&actual, &packed[i].X, sizeof(actual));
        CHECK(actual == expected[i]);
        CHECK(scene.Order[i] == original[i]);
        // Compute BVH leaves address the unpartitioned order beside the native ranges.
        uint32 leaf = 0;
        std::memcpy(&leaf, &packed[i].Z, sizeof(leaf));
        CHECK(leaf == original[i]);
    }
    uint32 base = 0;
    std::memcpy(&base, &packed[0].Y, sizeof(base));
    CHECK(base == PARTITION_SIZE);
    internal::PackGpuPreviewRayOrder(scene, false, packed.GetData());
    CHECK(packed[0].Y == 0);
    for (usize i = 0; i < TRIANGLE_COUNT; ++i)
    {
        uint32 actual = 0;
        uint32 leaf = 0;
        std::memcpy(&actual, &packed[i].X, sizeof(actual));
        std::memcpy(&leaf, &packed[i].Z, sizeof(leaf));
        CHECK(actual == original[i]);
        CHECK(leaf == original[i]);
    }
    for (renderer::MaterialAlpha alpha : {renderer::MaterialAlpha::Opaque, renderer::MaterialAlpha::Masked})
    {
        surfaces[0].Alpha = alpha;
        surfaces[1].Alpha = alpha;
        internal::PackGpuPreviewRayOrder(scene, true, packed.GetData());
        for (usize i = 0; i < TRIANGLE_COUNT; ++i)
        {
            uint32 actual = 0;
            std::memcpy(&actual, &packed[i].X, sizeof(actual));
            CHECK(actual == original[i]);
        }
    }
    scene.Order.Clear();
    packed[0].X = 1;
    internal::PackGpuPreviewRayOrder(scene, true, packed.GetData());
    CHECK(packed[0].X == 1);
}
TEST_CASE("Emitter bounds enclose their triangles with a normal cone and emission sidedness", "[scene-shader]")
{
    SceneFixture fixture;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->ShaderEmitterBounds.GetSize() == job->ShaderEmitters.GetSize());
    // The emitter is the single triangle (1,0), (1,1), (0,1) at z = 0.5.
    const internal::ReferenceEmitterBounds& triangle = job->ShaderEmitterBounds[0];
    CHECK(triangle.SphereWorld.Center.X == .5F);
    CHECK(triangle.SphereWorld.Center.Y == .5F);
    CHECK(triangle.SphereWorld.Center.Z == .5F);
    CHECK(triangle.SphereWorld.Radius == Catch::Approx(0.70710678F));
    CHECK(triangle.NormalAxisWorld.Z == 1);
    CHECK(triangle.CosConeHalfAngle == 1);
    CHECK(triangle.IsEmissionTwoSided == false);
    job.Reset();
    fixture.Materials[1].IsEmissionTwoSided = true;
    fixture.Slots[0] = 1; // Both triangles emit; lifting a corner folds them along the diagonal.
    fixture.Positions[0].Z = 1.5F;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->ShaderEmitterBounds.GetSize() == 1);
    const internal::ReferenceEmitterBounds& folded = job->ShaderEmitterBounds[0];
    CHECK(folded.IsEmissionTwoSided == true);
    CHECK(folded.SphereWorld.Center.Z == 1);
    CHECK(math::Length(folded.NormalAxisWorld) == Catch::Approx(1));
    CHECK(folded.CosConeHalfAngle < 1);
    for (const internal::ReferenceTriangle& face : job->Scene.Triangles)
    {
        CHECK(math::Dot(face.GeometricNormal, folded.NormalAxisWorld) >= folded.CosConeHalfAngle);
        for (const math::Vector3 positionWorld : face.Positions)
        {
            CHECK(math::Length(positionWorld - folded.SphereWorld.Center) <= folded.SphereWorld.Radius);
        }
    }
    job.Reset();
    fixture.Positions[0].Z = .5F;
    fixture.Indices = {{0, 1, 3, 0, 3, 1}}; // The same face twice, wound both ways: the normals cancel.
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job->ShaderEmitterBounds.GetSize() == 1);
    CHECK(job->ShaderEmitterBounds[0].CosConeHalfAngle == -1);
    CHECK(job->ShaderEmitterBounds[0].NormalAxisWorld.Z == 1);
    job.Reset();
    fixture.Materials[1].Emission = {0, 0, 0};
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(job->ShaderEmitterBounds.GetSize() == 0);
}

TEST_CASE("Graph ray scenes skip zero-area primitives before requiring a shading normal", "[scene-shader][degenerate]")
{
    SceneFixture fixture;
    for (math::Vector3& positionMesh : fixture.Positions)
    {
        positionMesh = {};
    }
    StaticArray<math::Vector3, VERTICES> normalsMesh{};
    fixture.Mesh.Geometry.Normals = normalsMesh.GetData();
    renderer::SceneShaderDiagnostics diagnostics;
    fixture.Scene.DiagnosticsOrNull = &diagnostics;
    core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
            rhi::RasterStatus::Ready);
    CHECK(diagnostics.SkippedTriangles == INDICES / 3);
    CHECK(job->Scene.Triangles.IsEmpty() == true);
    job.Reset();
    fixture.Positions[1] = {1, 0, 0};
    fixture.Positions[2] = {0, 1, 0};
    CHECK(internal::BuildMaterialGraphRayScene(fixture.Scene, fixture.Camera, BUDGET, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(job.Get() == nullptr);
}
