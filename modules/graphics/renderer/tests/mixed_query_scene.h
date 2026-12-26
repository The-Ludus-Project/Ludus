#pragma once

// The scene of the mixed query fixture (mixed_query_cases.h): meshes, analytic spheres, unbounded planes and a
// half-plane, a mesh lamp and a directional light. The GPU parity test submits it and the CPU oracle reads it.
// Test-only.

#include "mixed_query_cases.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <cmath>

namespace ludus::graphics::renderer::testing
{
/// Borrowed by the meshes, items and inputs it builds; neither copyable nor movable.
struct MixedQueryScene final
{
    /// Entries of the material table.
    // NOLINTNEXTLINE(performance-enum-size): 32-bit material table index.
    enum Material : foundation::uint32
    {
        Floor,
        Metal,
        Blue,
        Green,
        Masked,
        Lamp,
        MaterialCount,
    };
    static constexpr foundation::usize QUAD_VERTICES = 4;
    static constexpr foundation::usize QUAD_INDICES = 6;
    static constexpr foundation::usize MASK_VERTICES = 6;
    static constexpr foundation::usize MESH_COUNT = 4;
    static constexpr foundation::usize ANALYTIC_COUNT = 7;
    static constexpr foundation::usize FIELD_COUNT = 4;
    static constexpr foundation::usize TEXEL_BYTES = 4;
    static constexpr foundation::float32 BACK_Y = 8;
    static constexpr foundation::float32 MASK_Y = -2;
    static constexpr foundation::float32 LAMP_Z = 6;
    using Quad = foundation::StaticArray<foundation::math::Vector3, QUAD_VERTICES>;
    // Coincident with the back plane, at each side of the view.
    Quad TieHighPositions{{{-8, BACK_Y, 0}, {-4, BACK_Y, 0}, {-4, BACK_Y, 4}, {-8, BACK_Y, 4}}};
    Quad TieLowPositions{{{4, BACK_Y, 0}, {8, BACK_Y, 0}, {8, BACK_Y, 4}, {4, BACK_Y, 4}}};
    // Counterclockwise from below: the lamp faces down.
    Quad LampPositions{{{-1, 0, LAMP_Z}, {-1, 2, LAMP_Z}, {1, 2, LAMP_Z}, {1, 0, LAMP_Z}}};
    foundation::StaticArray<foundation::math::Vector3, MASK_VERTICES> MaskPositions{
        {{-3, MASK_Y, 0}, {-1, MASK_Y, 0}, {-2, MASK_Y, 2}, {1, MASK_Y, 0}, {4, MASK_Y, 0}, {2.5F, MASK_Y, 3}}};
    foundation::StaticArray<foundation::math::Vector4, MASK_VERTICES> MaskColors{
        {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 0}, {1, 1, 1, 0}, {1, 1, 1, 0}}};
    foundation::StaticArray<foundation::uint32, QUAD_INDICES> QuadIndices{{0, 1, 2, 0, 2, 3}};
    foundation::StaticArray<foundation::uint32, MASK_VERTICES> MaskIndices{{0, 1, 2, 3, 4, 5}};
    foundation::StaticArray<foundation::uint8, TEXEL_BYTES> Texel{{255, 255, 255, 255}};
    foundation::uint32 GreenBinding = Green;
    foundation::uint32 MaskedBinding = Masked;
    foundation::uint32 LampBinding = Lamp;
    foundation::StaticArray<RenderGraphMesh, MESH_COUNT> Meshes{};
    foundation::StaticArray<RenderGraphItem, MESH_COUNT> Items{};
    foundation::StaticArray<SceneShaderMaterial, MaterialCount> Materials{};
    // The constructor sets every kind.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    foundation::StaticArray<AnalyticSurface, ANALYTIC_COUNT> Surfaces{};
    /// Fields of the Field configuration; UseFields submits them.
    foundation::StaticArray<BoundedField, FIELD_COUNT> Fields{};
    DirectLight Sun;
    SceneShaderInputs Inputs;

    MixedQueryScene()
    {
        setQuad(0, TieHighPositions, GreenBinding, MIXED_QUERY_SOURCE_TIE_HIGH);
        setQuad(1, TieLowPositions, GreenBinding, MIXED_QUERY_SOURCE_TIE_LOW);
        setQuad(2, LampPositions, LampBinding, MIXED_QUERY_SOURCE_LAMP);
        constexpr foundation::usize MASK_MESH = 3;
        Meshes[MASK_MESH].Geometry = {MaskPositions.GetData(),
                                      MaskPositions.GetSize(),
                                      MaskIndices.GetData(),
                                      MaskIndices.GetSize()};
        Meshes[MASK_MESH].Geometry.Colors = {MaskColors.GetData(), MaskColors.GetSize()};
        setItem(MASK_MESH, MaskedBinding, MIXED_QUERY_SOURCE_MASK);
        setMaterials();
        // The copy of the floor is submitted first, so packed order and stable order disagree.
        Surfaces[0] = {MIXED_QUERY_SOURCE_FLOOR_COPY, AnalyticSurfaceKind::Plane, {}, Floor};
        Surfaces[1] = {MIXED_QUERY_SOURCE_FLOOR, AnalyticSurfaceKind::Plane, {}, Floor};
        Surfaces[2] = {MIXED_QUERY_SOURCE_BACK,
                       AnalyticSurfaceKind::Plane,
                       {{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}}, {0, BACK_Y, 0}},
                       Blue};
        constexpr foundation::usize SPHERE = 3;
        constexpr foundation::usize ELLIPSOID = 4;
        constexpr foundation::usize OCCLUDER = 5;
        Surfaces[SPHERE] = {MIXED_QUERY_SOURCE_SPHERE,
                            AnalyticSurfaceKind::Sphere,
                            {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0, 2, 1}},
                            Metal};
        Surfaces[ELLIPSOID] = {MIXED_QUERY_SOURCE_ELLIPSOID,
                               AnalyticSurfaceKind::Sphere,
                               {{{-1, 0, 0}, {0, .75F, 0}, {0, 0, .5F}}, {3, 2, .5F}},
                               Green};
        Surfaces[OCCLUDER] = {MIXED_QUERY_SOURCE_OCCLUDER,
                              AnalyticSurfaceKind::Sphere,
                              {{{2, 0, 0}, {0, 2, 0}, {0, 0, 2}}, {0, -20, 6}},
                              Floor};
        constexpr foundation::usize HALF = 6;
        constexpr foundation::float32 HALF_X = 20;
        constexpr foundation::float32 HALF_EDGE_Z = 2;
        Surfaces[HALF] = {MIXED_QUERY_SOURCE_HALF,
                          AnalyticSurfaceKind::HalfPlane,
                          {{{0, 0, 1}, {0, 1, 0}, {-1, 0, 0}}, {HALF_X, 0, HALF_EDGE_Z}},
                          Green};
        // Travels from the occluder's centre to the world origin.
        const foundation::float32 length = std::sqrt(20.0F * 20.0F + 6.0F * 6.0F);
        Sun.SourceId = 1;
        Sun.Kind = LightKind::Directional;
        Sun.Intensity = 2;
        Sun.Direction = {0, 20.0F / length, -6.0F / length};
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        Inputs.Lights = {&Sun, 1};
        Inputs.AnalyticSurfaces = {Surfaces.GetData(), Surfaces.GetSize()};
    }
    /// Add the bounded fields that mixed_query_cases.h places to the submitted scene.
    void UseFields()
    {
        // A rounded box under uneven scale. It crosses the floor plane and the covered masked triangle.
        Fields[0].SourceId = MIXED_QUERY_SOURCE_FIELD_ROOM;
        Fields[0].FieldToWorld = {{{1.2F, 0, 0}, {0, 0.8F, 0}, {0, 0, 2}}, {-2, MASK_Y, 0.5F}};
        Fields[0].HalfExtent = {0.25F, 0.25F, 0.25F};
        Fields[0].Radius = 0.25F;
        Fields[0].MaterialIndex = Metal;
        Fields[1].SourceId = MIXED_QUERY_SOURCE_FIELD_SHADE;
        Fields[1].FieldToWorld.Translation = {6, -20, 6};
        Fields[1].HalfExtent = {};
        Fields[1].Radius = 1.5F;
        Fields[1].MaterialIndex = Floor;
        Fields[2].SourceId = MIXED_QUERY_SOURCE_FIELD_EXHAUSTED;
        Fields[2].FieldToWorld.Translation = {0, -6, -5};
        Fields[2].Radius = 0.5F;
        Fields[2].MaximumSteps = 2;
        Fields[2].MaterialIndex = Floor;
        constexpr foundation::usize SHEET = 3;
        Fields[SHEET].SourceId = MIXED_QUERY_SOURCE_FIELD_SHEET;
        Fields[SHEET].FieldToWorld.Translation = {4, -6, -5};
        Fields[SHEET].HalfExtent = {1, 0, 1};
        Fields[SHEET].MaterialIndex = Floor;
        Inputs.Fields = {Fields.GetData(), Fields.GetSize()};
    }
    MixedQueryScene(const MixedQueryScene&) = delete;
    MixedQueryScene& operator=(const MixedQueryScene&) = delete;

private:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): table binding, then source identity.
    void setItem(foundation::usize index, const foundation::uint32& binding, foundation::uint64 sourceId)
    {
        Meshes[index].MaterialBindings = {&binding, 1};
        Items[index].SourceId = sourceId;
        Items[index].MeshIndex = static_cast<foundation::uint32>(index);
        Items[index].Material.Color = {1, 1, 1, 1};
    }
    void setQuad(foundation::usize index,
                 const Quad& positions,
                 const foundation::uint32& binding,
                 foundation::uint64 sourceId)
    {
        Meshes[index].Geometry = {positions.GetData(),
                                  positions.GetSize(),
                                  QuadIndices.GetData(),
                                  QuadIndices.GetSize()};
        setItem(index, binding, sourceId);
    }
    void setMaterials()
    {
        Materials[Floor].BaseColor = {.6F, .6F, .6F};
        Materials[Floor].Roughness = 1;
        Materials[Metal].BaseColor = {.9F, .6F, .3F};
        Materials[Metal].Metallic = 1;
        Materials[Metal].Roughness = .4F;
        Materials[Blue].BaseColor = {.3F, .4F, .8F};
        Materials[Blue].Roughness = .7F;
        Materials[Green].BaseColor = {.2F, .7F, .3F};
        Materials[Green].Roughness = .5F;
        Materials[Masked].BaseColor = {.8F, .8F, .2F};
        Materials[Masked].IsAlphaMasked = true;
        Materials[Masked].AlphaCutoff = .5F;
        Materials[Masked]
            .ColorTexture = {Texel.GetData(), Texel.GetSize(), Texel.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Srgb};
        Materials[Lamp].BaseColor = {0, 0, 0};
        Materials[Lamp].Emission = {6, 5, 4};
        Materials[Lamp].IsEmissionTwoSided = false;
    }
};
} // namespace ludus::graphics::renderer::testing
