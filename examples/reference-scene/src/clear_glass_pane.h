#pragma once

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

namespace ludus::examples::clear_glass
{
using namespace foundation;
namespace renderer = ludus::graphics::renderer;
namespace sceneFormat = ludus::content::scene_format;
inline constexpr usize QUAD_VERTEX_COUNT = 4;
inline constexpr usize QUAD_INDEX_COUNT = 6;
inline constexpr usize FACE_COUNT = 6;
inline constexpr usize SLAB_VERTEX_COUNT = FACE_COUNT * QUAD_VERTEX_COUNT;
inline constexpr usize SLAB_INDEX_COUNT = FACE_COUNT * QUAD_INDEX_COUNT;
inline constexpr usize OBJECT_COUNT = 4;
inline constexpr usize MATERIAL_COUNT = 3;
inline constexpr float32 GLASS_INDEX = sceneFormat::DEFAULT_DIELECTRIC_ETA;
inline constexpr float32 BACKPLATE_DEPTH_WORLD = -1;
inline constexpr float32 BACKPLATE_HALF_HEIGHT_WORLD = 3;
inline constexpr float32 BACKPLATE_DARK_EDGE_WORLD = -12;
inline constexpr float32 BACKPLATE_BRIGHT_EDGE_WORLD = 10;
inline constexpr uint32 QUAD_UPPER_RIGHT_VERTEX = QUAD_VERTEX_COUNT - 1;
inline constexpr float32 VIEW_HALF_WIDTH_WORLD = 2;
inline constexpr float32 VIEW_HALF_HEIGHT_WORLD = 2;
inline constexpr float32 REFLECTION_RADIANCE = 0.5F;
inline constexpr float32 BRIGHT_TRANSMISSION_RADIANCE = 0.75F;
inline constexpr float32 DARK_TRANSMISSION_RADIANCE = 0.125F;
/// The comparison pairs both thicknesses with the same real index.
inline constexpr float32 THIN_SLAB_METRES = 0.2F;
inline constexpr float32 THICK_SLAB_METRES = 0.45F;
inline constexpr float32 OBLIQUE_COSINE = 0.5F;

struct PaneScene final
{
    StaticArray<math::Vector3, SLAB_VERTEX_COUNT> PanePositionsWorld{};
    StaticArray<math::Vector3, SLAB_VERTEX_COUNT> PaneNormalsWorld{};
    StaticArray<uint32, SLAB_INDEX_COUNT> PaneIndices{};
    StaticArray<math::Vector3, QUAD_VERTEX_COUNT> DarkPositionsWorld{
        {{BACKPLATE_DARK_EDGE_WORLD, -BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD},
         {0, -BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD},
         {BACKPLATE_DARK_EDGE_WORLD, BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD},
         {0, BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD}}};
    StaticArray<math::Vector3, QUAD_VERTEX_COUNT> BrightPositionsWorld{
        {{0, -BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD},
         {BACKPLATE_BRIGHT_EDGE_WORLD, -BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD},
         {0, BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD},
         {BACKPLATE_BRIGHT_EDGE_WORLD, BACKPLATE_HALF_HEIGHT_WORLD, BACKPLATE_DEPTH_WORLD}}};
    StaticArray<math::Vector3, QUAD_VERTEX_COUNT> BackplateNormalsWorld{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    StaticArray<uint32, QUAD_INDEX_COUNT> QuadIndices{{0, 1, 2, 1, QUAD_UPPER_RIGHT_VERTEX, 2}};
    StaticArray<uint32, MATERIAL_COUNT> MaterialIndices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> Meshes{};
    StaticArray<renderer::RenderGraphItem, OBJECT_COUNT> Items{};
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> Materials{};
    renderer::SceneShaderInputs Inputs;

    PaneScene(const PaneScene&) = delete;
    PaneScene& operator=(const PaneScene&) = delete;

    explicit PaneScene(float32 thicknessMetres) noexcept
    {
        // The wave-relay pane fixture's front quad, with a parallel back and four outward-wound sides.
        constexpr float32 PANE_HALF_WIDTH_WORLD = 14;
        constexpr float32 PANE_HALF_HEIGHT_WORLD = 2;
        const float32 backWorld = -thicknessMetres;
        const float32 w = PANE_HALF_WIDTH_WORLD;
        const float32 h = PANE_HALF_HEIGHT_WORLD;
        using Quad = StaticArray<math::Vector3, QUAD_VERTEX_COUNT>;
        const StaticArray<Quad, FACE_COUNT> faces{{
            {{{-w, -h, 0}, {w, -h, 0}, {-w, h, 0}, {w, h, 0}}},
            {{{w, -h, backWorld}, {-w, -h, backWorld}, {w, h, backWorld}, {-w, h, backWorld}}},
            {{{-w, -h, backWorld}, {-w, -h, 0}, {-w, h, backWorld}, {-w, h, 0}}},
            {{{w, -h, 0}, {w, -h, backWorld}, {w, h, 0}, {w, h, backWorld}}},
            {{{-w, -h, backWorld}, {w, -h, backWorld}, {-w, -h, 0}, {w, -h, 0}}},
            {{{-w, h, 0}, {w, h, 0}, {-w, h, backWorld}, {w, h, backWorld}}},
        }};
        constexpr StaticArray<math::Vector3, FACE_COUNT> NORMALS_WORLD{{
            {0, 0, 1},
            {0, 0, -1},
            {-1, 0, 0},
            {1, 0, 0},
            {0, -1, 0},
            {0, 1, 0},
        }};
        for (usize face = 0; face < faces.GetSize(); ++face)
        {
            const math::Vector3 normalWorld = NORMALS_WORLD[face];
            for (usize vertex = 0; vertex < QUAD_VERTEX_COUNT; ++vertex)
            {
                PanePositionsWorld[face * QUAD_VERTEX_COUNT + vertex] = faces[face][vertex];
                PaneNormalsWorld[face * QUAD_VERTEX_COUNT + vertex] = normalWorld;
            }
            for (usize index = 0; index < QUAD_INDEX_COUNT; ++index)
            {
                PaneIndices[face * QUAD_INDEX_COUNT + index] =
                    static_cast<uint32>(face * QUAD_VERTEX_COUNT) + QuadIndices[index];
            }
        }
        Meshes[0].Geometry = {PanePositionsWorld.GetData(),
                              PanePositionsWorld.GetSize(),
                              PaneIndices.GetData(),
                              PaneIndices.GetSize()};
        Meshes[0].Geometry.Normals = PaneNormalsWorld.GetData();
        Meshes[1].Geometry = {DarkPositionsWorld.GetData(),
                              DarkPositionsWorld.GetSize(),
                              QuadIndices.GetData(),
                              QuadIndices.GetSize()};
        Meshes[2].Geometry = {BrightPositionsWorld.GetData(),
                              BrightPositionsWorld.GetSize(),
                              QuadIndices.GetData(),
                              QuadIndices.GetSize()};
        Meshes[1].Geometry.Normals = BackplateNormalsWorld.GetData();
        Meshes[2].Geometry.Normals = BackplateNormalsWorld.GetData();
        Materials[0].Scattering =
            sceneFormat::MakeDielectricScattering(sceneFormat::MaterialModel::Dielectric, {GLASS_INDEX, 0});
        constexpr float32 LEGACY_REFLECTANCE = sceneFormat::DIELECTRIC_FALLBACK_REFLECTANCE;
        Materials[0].BaseColor = {LEGACY_REFLECTANCE, LEGACY_REFLECTANCE, LEGACY_REFLECTANCE};
        for (usize index = 1; index < MATERIAL_COUNT; ++index)
        {
            Materials[index].BaseColor = {};
            Materials[index].Roughness = 1;
            Materials[index].Scattering.Model = sceneFormat::MaterialModel::Diffuse;
            Materials[index].IsEmissionTwoSided = true;
            Materials[index].ShouldRegisterRasterMeshLight = false;
        }
        Materials[1].Emission = {0, DARK_TRANSMISSION_RADIANCE, 0};
        Materials[2].Emission = {0, BRIGHT_TRANSMISSION_RADIANCE, 0};
        for (usize index = 0; index < MATERIAL_COUNT; ++index)
        {
            Meshes[index].MaterialBindings = {&MaterialIndices[index], 1};
            Items[index].SourceId = index + 1;
            Items[index].MeshIndex = static_cast<uint32>(index);
        }
        Items[OBJECT_COUNT - 1] = Items[0];
        Items[OBJECT_COUNT - 1].SourceId = OBJECT_COUNT;
        // Back pane covers only the right part of the view. Its front sits behind the first pane's exit.
        constexpr float32 PANE_GAP_METRES = 0.05F;
        constexpr float32 BACK_PANE_WIDTH_SCALE = 2.0F / PANE_HALF_WIDTH_WORLD;
        Items[OBJECT_COUNT - 1].MeshToWorld.Columns[0].X = BACK_PANE_WIDTH_SCALE;
        Items[OBJECT_COUNT - 1].MeshToWorld.Translation = {2, 0, backWorld - PANE_GAP_METRES};
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        Inputs.Environment = {REFLECTION_RADIANCE, 0, 0};
    }
};

struct PaneView final
{
    float32 IncidentCosine = 1;
    float32 ThicknessMetres = 0;
};

[[nodiscard]] inline bool MakePaneCamera(PaneView view, renderer::ViewDescription& outCamera) noexcept
{
    const float32 cosine = view.IncidentCosine;
    const float32 sine = math::Sqrt(1 - cosine * cosine);
    // Keep every near-plane ray in air even at grazing incidence. A nearer ortho plane would
    // start some rays inside a slab and make the paired comparison a different transport case.
    constexpr float32 VIEW_DISTANCE_METRES = 16;
    constexpr float32 FAR_METRES = 40;
    const math::Vector3 backplateOriginWorld{0, 0, BACKPLATE_DEPTH_WORLD};
    renderer::ViewDescription camera;
    camera.CameraPosition = backplateOriginWorld + math::Vector3{sine, 0, cosine} * VIEW_DISTANCE_METRES;
    camera.CameraForward = {-sine, 0, -cosine};
    camera.OrthographicCamera = true;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.RasterClearGlassThicknessMetres = view.ThicknessMetres;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    if (math::TryLookAt(camera.CameraPosition, backplateOriginWorld, {0, 1, 0}, worldToView) !=
            math::MathStatus::Success ||
        math::TryOrthographicReverseZ(-VIEW_HALF_WIDTH_WORLD,
                                      VIEW_HALF_WIDTH_WORLD,
                                      -VIEW_HALF_HEIGHT_WORLD,
                                      VIEW_HALF_HEIGHT_WORLD,
                                      1,
                                      FAR_METRES,
                                      viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    camera.WorldToClip = viewToClip * worldToView;
    outCamera = camera;
    return true;
}

} // namespace ludus::examples::clear_glass
