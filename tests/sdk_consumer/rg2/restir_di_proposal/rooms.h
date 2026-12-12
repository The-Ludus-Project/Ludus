#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

namespace ludus::graphics::renderer::testing::rooms
{
using namespace ludus::foundation;
constexpr uint32 ROOM_WIDTH = 96;
constexpr uint32 ROOM_HEIGHT = 64;

constexpr usize CORNELL_QUAD_COUNT = 7;
constexpr usize CORNELL_QUAD_CORNERS = 4;
constexpr usize CORNELL_VERTEX_COUNT = CORNELL_QUAD_COUNT * CORNELL_QUAD_CORNERS;
constexpr usize CORNELL_TRIANGLE_COUNT = CORNELL_QUAD_COUNT * 2;
constexpr usize CORNELL_INDEX_COUNT = CORNELL_TRIANGLE_COUNT * 3;
constexpr usize CORNELL_MATERIAL_COUNT = 4;
constexpr uint32 CORNELL_WHITE = 0;
constexpr uint32 CORNELL_RED = 1;
constexpr uint32 CORNELL_GREEN = 2;
constexpr uint32 CORNELL_LIGHT = 3;
/// A Cornell-box-style room spanning [-1, 1] on every axis, open toward a camera on +Z. Each quad's
/// corners wind counterclockwise seen from inside the room, so every geometric normal faces inward.
constexpr StaticArray<math::Vector3, CORNELL_VERTEX_COUNT> CORNELL_CORNERS_WORLD{{
    // Floor, ceiling and back wall.
    {-1, -1, 1},
    {1, -1, 1},
    {1, -1, -1},
    {-1, -1, -1},
    {-1, 1, -1},
    {1, 1, -1},
    {1, 1, 1},
    {-1, 1, 1},
    {-1, -1, -1},
    {1, -1, -1},
    {1, 1, -1},
    {-1, 1, -1},
    // Left and right walls.
    {-1, -1, 1},
    {-1, -1, -1},
    {-1, 1, -1},
    {-1, 1, 1},
    {1, -1, -1},
    {1, -1, 1},
    {1, 1, 1},
    {1, 1, -1},
    // A one-sided ceiling light facing down, then the top of a block that shadows the floor.
    {-.35F, .98F, -.35F},
    {.35F, .98F, -.35F},
    {.35F, .98F, .35F},
    {-.35F, .98F, .35F},
    {-.5F, -.3F, 0},
    {0, -.3F, 0},
    {0, -.3F, -.5F},
    {-.5F, -.3F, -.5F},
}};
constexpr StaticArray<uint32, CORNELL_QUAD_COUNT> CORNELL_QUAD_MATERIALS{
    {CORNELL_WHITE, CORNELL_WHITE, CORNELL_WHITE, CORNELL_RED, CORNELL_GREEN, CORNELL_LIGHT, CORNELL_WHITE}};
constexpr float32 CORNELL_EYE_Z_WORLD = 3.4F;

/// The lit room, its materials and a conventional-depth perspective camera. The mesh borrows this
/// object's arrays, so it is neither copied nor moved.
struct CornellBox final
{
    StaticArray<math::Vector3, CORNELL_VERTEX_COUNT> Positions = CORNELL_CORNERS_WORLD;
    StaticArray<uint32, CORNELL_INDEX_COUNT> Indices{};
    StaticArray<uint32, CORNELL_TRIANGLE_COUNT> Slots{};
    StaticArray<uint32, CORNELL_MATERIAL_COUNT> Bindings{{CORNELL_WHITE, CORNELL_RED, CORNELL_GREEN, CORNELL_LIGHT}};
    StaticArray<renderer::SceneShaderMaterial, CORNELL_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;
    CornellBox()
    {
        for (usize quad = 0; quad < CORNELL_QUAD_COUNT; ++quad)
        {
            const uint32 first = static_cast<uint32>(quad * CORNELL_QUAD_CORNERS);
            constexpr usize QUAD_INDEX_COUNT = 6;
            const StaticArray<uint32, QUAD_INDEX_COUNT> corners{{0, 1, 2, 0, 2, 3}};
            for (usize corner = 0; corner < QUAD_INDEX_COUNT; ++corner)
            {
                Indices[quad * QUAD_INDEX_COUNT + corner] = first + corners[corner];
            }
            Slots[quad * 2] = CORNELL_QUAD_MATERIALS[quad];
            Slots[quad * 2 + 1] = CORNELL_QUAD_MATERIALS[quad];
        }
        Materials[CORNELL_WHITE].BaseColor = {.8F, .8F, .8F};
        Materials[CORNELL_RED].BaseColor = {.8F, .1F, .1F};
        Materials[CORNELL_GREEN].BaseColor = {.1F, .8F, .1F};
        Materials[CORNELL_LIGHT].BaseColor = {.8F, .8F, .8F};
        Materials[CORNELL_LIGHT].Emission = {12, 12, 12};
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        // Right-handed view down -Z from the eye; clip depth 0 at the near plane and 1 at the far plane.
        constexpr float32 FOCAL_LENGTH = 2.2F;
        constexpr float32 NEAR_WORLD = .5F;
        constexpr float32 FAR_WORLD = 10;
        constexpr float32 DEPTH_SCALE = FAR_WORLD / (NEAR_WORLD - FAR_WORLD);
        const float32 aspect = static_cast<float32>(ROOM_WIDTH) / static_cast<float32>(ROOM_HEIGHT);
        math::Matrix4& worldToClip = Cameras[0].WorldToClip;
        worldToClip.Columns[0] = {FOCAL_LENGTH / aspect, 0, 0, 0};
        worldToClip.Columns[1] = {0, FOCAL_LENGTH, 0, 0};
        worldToClip.Columns[2] = {0, 0, DEPTH_SCALE, -1};
        worldToClip.Columns[3] = {0, 0, DEPTH_SCALE * (NEAR_WORLD - CORNELL_EYE_Z_WORLD), CORNELL_EYE_Z_WORLD};
        Cameras[0].CameraPosition = {0, 0, CORNELL_EYE_Z_WORLD};
    }
    CornellBox(const CornellBox&) = delete;
    CornellBox& operator=(const CornellBox&) = delete;
};

constexpr usize MANY_EMITTER_GRID = 4;
constexpr usize MANY_EMITTER_COUNT = MANY_EMITTER_GRID * MANY_EMITTER_GRID;
/// Floor, ceiling, back, left and right walls and the block top of the Cornell room, without its ceiling light.
constexpr usize MANY_EMITTER_ROOM_QUAD_COUNT = 6;
constexpr usize MANY_EMITTER_QUAD_COUNT = MANY_EMITTER_ROOM_QUAD_COUNT + MANY_EMITTER_COUNT;
constexpr usize MANY_EMITTER_QUAD_CORNERS = 4;
constexpr usize MANY_EMITTER_QUAD_INDICES = 6;
constexpr usize MANY_EMITTER_VERTEX_COUNT = MANY_EMITTER_QUAD_COUNT * MANY_EMITTER_QUAD_CORNERS;
constexpr usize MANY_EMITTER_INDEX_COUNT = MANY_EMITTER_QUAD_COUNT * MANY_EMITTER_QUAD_INDICES;
constexpr usize MANY_EMITTER_TRIANGLE_COUNT = MANY_EMITTER_QUAD_COUNT * 2;
constexpr uint32 MANY_EMITTER_WHITE = 0;
constexpr uint32 MANY_EMITTER_RED = 1;
constexpr uint32 MANY_EMITTER_GREEN = 2;
constexpr uint32 MANY_EMITTER_FIRST_LIGHT = 3;
constexpr usize MANY_EMITTER_MATERIAL_COUNT = MANY_EMITTER_FIRST_LIGHT + MANY_EMITTER_COUNT;
/// The Cornell room quads kept by the many-emitter room, as first corners in CORNELL_CORNERS_WORLD.
constexpr StaticArray<usize, MANY_EMITTER_ROOM_QUAD_COUNT> MANY_EMITTER_ROOM_QUAD_FIRST_CORNERS{{0, 4, 8, 12, 16, 24}};
constexpr StaticArray<uint32, MANY_EMITTER_ROOM_QUAD_COUNT> MANY_EMITTER_ROOM_QUAD_MATERIALS{{MANY_EMITTER_WHITE,
                                                                                              MANY_EMITTER_WHITE,
                                                                                              MANY_EMITTER_WHITE,
                                                                                              MANY_EMITTER_RED,
                                                                                              MANY_EMITTER_GREEN,
                                                                                              MANY_EMITTER_WHITE}};

/// Write the two triangles of quad `quad`, whose corners are positions 4 quad to 4 quad + 3 in winding order, into
/// indices and give both the material slot `material`. indices and slots hold every quad's entries.
// Both output arrays belong to the same scene and have distinct element addressing below.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
inline void WriteQuad(usize quad, uint32 material, uint32* indices, uint32* slots)
{
    LUDUS_ASSERT(indices != nullptr);
    LUDUS_ASSERT(slots != nullptr);
    const uint32 first = static_cast<uint32>(quad * MANY_EMITTER_QUAD_CORNERS);
    const StaticArray<uint32, MANY_EMITTER_QUAD_INDICES> corners{{0, 1, 2, 0, 2, 3}};
    for (usize corner = 0; corner < MANY_EMITTER_QUAD_INDICES; ++corner)
    {
        indices[quad * MANY_EMITTER_QUAD_INDICES + corner] = first + corners[corner];
    }
    slots[quad * 2] = material;
    slots[quad * 2 + 1] = material;
}

/// The Cornell room with its ceiling light replaced by a 4 x 4 grid of small one-sided emitters, each its own material,
/// whose power spans a factor of 64. White surfaces are a rough dielectric, so both of Peters' techniques matter.
/// Veach and Guibas light sampling picks emitters uniformly and points by area; RIS adapts to power and to the
/// receiver. The mesh borrows this object's arrays, so it is neither copied nor moved.
struct ManyEmitterRoom final
{
    StaticArray<math::Vector3, MANY_EMITTER_VERTEX_COUNT> Positions{};
    StaticArray<uint32, MANY_EMITTER_INDEX_COUNT> Indices{};
    StaticArray<uint32, MANY_EMITTER_TRIANGLE_COUNT> Slots{};
    StaticArray<uint32, MANY_EMITTER_MATERIAL_COUNT> Bindings{};
    StaticArray<renderer::SceneShaderMaterial, MANY_EMITTER_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;
    ManyEmitterRoom()
    {
        for (usize quad = 0; quad < MANY_EMITTER_ROOM_QUAD_COUNT; ++quad)
        {
            for (usize corner = 0; corner < MANY_EMITTER_QUAD_CORNERS; ++corner)
            {
                Positions[quad * MANY_EMITTER_QUAD_CORNERS + corner] =
                    CORNELL_CORNERS_WORLD[MANY_EMITTER_ROOM_QUAD_FIRST_CORNERS[quad] + corner];
            }
            WriteQuad(quad, MANY_EMITTER_ROOM_QUAD_MATERIALS[quad], Indices.GetData(), Slots.GetData());
        }
        // Tiles face down like the Cornell light, with its corner order; centers 0.4 apart, sides 0.16 long.
        constexpr float32 TILE_HEIGHT_WORLD = .98F;
        constexpr float32 TILE_FIRST_CENTER_WORLD = -.6F;
        constexpr float32 TILE_SPACING_WORLD = .4F;
        constexpr float32 TILE_HALF_SIDE_WORLD = .08F;
        constexpr usize EMISSION_LEVEL_COUNT = 4;
        constexpr StaticArray<float32, EMISSION_LEVEL_COUNT> EMISSION_LEVELS{{.5F, 2, 8, 32}};
        constexpr usize TINT_COUNT = 3;
        constexpr StaticArray<math::Vector3, TINT_COUNT> TINTS{{{1, 1, 1}, {1, .6F, .3F}, {.3F, .6F, 1}}};
        for (usize tile = 0; tile < MANY_EMITTER_COUNT; ++tile)
        {
            const float32 centerX =
                TILE_FIRST_CENTER_WORLD + TILE_SPACING_WORLD * static_cast<float32>(tile % MANY_EMITTER_GRID);
            const usize tileRow = tile / MANY_EMITTER_GRID;
            const float32 centerZ = TILE_FIRST_CENTER_WORLD + TILE_SPACING_WORLD * static_cast<float32>(tileRow);
            const usize quad = MANY_EMITTER_ROOM_QUAD_COUNT + tile;
            const usize first = quad * MANY_EMITTER_QUAD_CORNERS;
            Positions[first] = {centerX - TILE_HALF_SIDE_WORLD, TILE_HEIGHT_WORLD, centerZ - TILE_HALF_SIDE_WORLD};
            Positions[first + 1] = {centerX + TILE_HALF_SIDE_WORLD, TILE_HEIGHT_WORLD, centerZ - TILE_HALF_SIDE_WORLD};
            Positions[first + 2] = {centerX + TILE_HALF_SIDE_WORLD, TILE_HEIGHT_WORLD, centerZ + TILE_HALF_SIDE_WORLD};
            Positions[first + 3] = {centerX - TILE_HALF_SIDE_WORLD, TILE_HEIGHT_WORLD, centerZ + TILE_HALF_SIDE_WORLD};
            const uint32 material = MANY_EMITTER_FIRST_LIGHT + static_cast<uint32>(tile);
            WriteQuad(quad, material, Indices.GetData(), Slots.GetData());
            // Levels and tints cycle with different periods, so neighbors differ in both.
            Materials[material].BaseColor = {.8F, .8F, .8F};
            Materials[material].Emission =
                TINTS[tile % TINT_COUNT] * EMISSION_LEVELS[(tile * 3) % EMISSION_LEVEL_COUNT];
        }
        constexpr float32 DIELECTRIC_ROUGHNESS = .4F;
        Materials[MANY_EMITTER_WHITE].BaseColor = {.8F, .8F, .8F};
        Materials[MANY_EMITTER_WHITE].Roughness = DIELECTRIC_ROUGHNESS;
        Materials[MANY_EMITTER_RED].BaseColor = {.8F, .1F, .1F};
        Materials[MANY_EMITTER_GREEN].BaseColor = {.1F, .8F, .1F};
        for (uint32 material = 0; material < MANY_EMITTER_MATERIAL_COUNT; ++material)
        {
            Bindings[material] = material;
        }
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        // The Cornell room's camera.
        const CornellBox cornell;
        Cameras[0] = cornell.Cameras[0];
    }
    ManyEmitterRoom(const ManyEmitterRoom&) = delete;
    ManyEmitterRoom& operator=(const ManyEmitterRoom&) = delete;
};

} // namespace ludus::graphics::renderer::testing::rooms
