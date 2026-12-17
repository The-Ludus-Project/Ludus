#pragma once

// The scene of the scene query v2 parity fixture (scene_query_cases.h), shared by the CPU oracle tests and the GPU
// parity test: a wall, a masked mesh with a covered and a hole triangle, and one tie triangle drawn by two coincident
// instances, the higher source first. Test-only.

#include "scene_query_cases.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

namespace ludus::graphics::renderer::testing
{
/// Borrowed by the meshes, items and inputs it builds; neither copyable nor movable.
struct SceneQueryScene final
{
    static constexpr foundation::usize WALL_VERTICES = 4;
    static constexpr foundation::usize WALL_INDICES = 6;
    static constexpr foundation::usize MASKED_VERTICES = 6;
    static constexpr foundation::usize MASKED_INDICES = 6;
    static constexpr foundation::usize TIE_VERTICES = 3;
    static constexpr foundation::usize MESH_COUNT = 3;
    static constexpr foundation::usize ITEM_COUNT = 4;
    static constexpr foundation::usize TEXEL_BYTES = 4;
    static constexpr foundation::float32 HALF_WALL = 4;
    static constexpr foundation::float32 TIE_Z = -.5F;
    foundation::StaticArray<foundation::math::Vector3, WALL_VERTICES> WallPositions{
        {{-HALF_WALL, -HALF_WALL, SCENE_QUERY_WALL_Z},
         {HALF_WALL, -HALF_WALL, SCENE_QUERY_WALL_Z},
         {HALF_WALL, HALF_WALL, SCENE_QUERY_WALL_Z},
         {-HALF_WALL, HALF_WALL, SCENE_QUERY_WALL_Z}}};
    foundation::StaticArray<foundation::uint32, WALL_INDICES> WallIndices{{0, 1, 2, 0, 2, 3}};
    foundation::StaticArray<foundation::math::Vector3, MASKED_VERTICES> MaskedPositions{{{-3, -1, SCENE_QUERY_MASKED_Z},
                                                                                         {-1, -1, SCENE_QUERY_MASKED_Z},
                                                                                         {-2, 1, SCENE_QUERY_MASKED_Z},
                                                                                         {1, -1, SCENE_QUERY_MASKED_Z},
                                                                                         {3, -1, SCENE_QUERY_MASKED_Z},
                                                                                         {2, 1, SCENE_QUERY_MASKED_Z}}};
    foundation::StaticArray<foundation::uint32, MASKED_INDICES> MaskedIndices{{0, 1, 2, 3, 4, 5}};
    foundation::StaticArray<foundation::math::Vector4, MASKED_VERTICES> MaskedColors{
        {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 0}, {1, 1, 1, 0}, {1, 1, 1, 0}}};
    foundation::StaticArray<foundation::math::Vector3, TIE_VERTICES> TiePositions{
        {{-1, 2, TIE_Z}, {1, 2, TIE_Z}, {0, 4, TIE_Z}}};
    foundation::StaticArray<foundation::uint32, TIE_VERTICES> TieIndices{{0, 1, 2}};
    foundation::StaticArray<foundation::uint8, TEXEL_BYTES> Texel{{255, 255, 255, 255}};
    foundation::uint32 MaskedBinding = 0;
    foundation::StaticArray<RenderGraphMesh, MESH_COUNT> Meshes{};
    foundation::StaticArray<RenderGraphItem, ITEM_COUNT> Items{};
    SceneShaderMaterial MaskedMaterial;
    SceneShaderInputs Inputs;

    SceneQueryScene()
    {
        Meshes[0].Geometry = {WallPositions.GetData(),
                              WallPositions.GetSize(),
                              WallIndices.GetData(),
                              WallIndices.GetSize()};
        Meshes[1].Geometry = {MaskedPositions.GetData(),
                              MaskedPositions.GetSize(),
                              MaskedIndices.GetData(),
                              MaskedIndices.GetSize()};
        Meshes[1].Geometry.Colors = {MaskedColors.GetData(), MaskedColors.GetSize()};
        Meshes[1].MaterialBindings = {&MaskedBinding, 1};
        Meshes[2].Geometry = {TiePositions.GetData(),
                              TiePositions.GetSize(),
                              TieIndices.GetData(),
                              TieIndices.GetSize()};
        constexpr foundation::StaticArray<foundation::uint64, ITEM_COUNT> SOURCES{{SCENE_QUERY_WALL_SOURCE,
                                                                                   SCENE_QUERY_MASKED_SOURCE,
                                                                                   SCENE_QUERY_TIE_HIGH_SOURCE,
                                                                                   SCENE_QUERY_TIE_LOW_SOURCE}};
        constexpr foundation::StaticArray<foundation::uint32, ITEM_COUNT> MESHES{{0, 1, 2, 2}};
        for (foundation::usize item = 0; item < ITEM_COUNT; ++item)
        {
            Items[item].SourceId = SOURCES[item];
            Items[item].MeshIndex = MESHES[item];
            Items[item].Material.Color = {1, 1, 1, 1};
        }
        constexpr foundation::float32 ALPHA_CUTOFF = .5F;
        MaskedMaterial.BaseColor = {1, 1, 1};
        MaskedMaterial.IsAlphaMasked = true;
        MaskedMaterial.AlphaCutoff = ALPHA_CUTOFF;
        MaskedMaterial
            .ColorTexture = {Texel.GetData(), Texel.GetSize(), Texel.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Srgb};
        Inputs.Materials = {&MaskedMaterial, 1};
    }
    SceneQueryScene(const SceneQueryScene&) = delete;
    SceneQueryScene& operator=(const SceneQueryScene&) = delete;
};
} // namespace ludus::graphics::renderer::testing
