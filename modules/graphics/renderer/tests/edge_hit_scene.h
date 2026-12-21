#pragma once

// The scene and requests of the checked edge construction fixture (edge_hit_cases.h), shared by the CPU twin tests and
// the GPU parity test: a right-angle wedge drawn by two coincident instances, flat, fin, duplicate, nonmanifold and
// alpha-masked variants, and the wedge moved 1 km away. MakeEdgeHitCaseRequest repeats the fixture shader's request
// arithmetic in binary32. Test-only.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "../src/internal/scene_edge_hit.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "edge_hit_cases.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>

namespace ludus::graphics::renderer::testing
{
/// Borrowed by the meshes, items and inputs it builds; neither copyable nor movable.
struct EdgeHitScene final
{
    static constexpr foundation::usize WEDGE_VERTICES = 4;
    static constexpr foundation::usize WEDGE_INDICES = 6;
    static constexpr foundation::usize NONMANIFOLD_VERTICES = 5;
    static constexpr foundation::usize NONMANIFOLD_INDICES = 9;
    static constexpr foundation::usize DUPLICATE_VERTICES = 3;
    static constexpr foundation::usize MESH_COUNT = 7;
    static constexpr foundation::usize ITEM_COUNT = 8;
    static constexpr foundation::usize TEXEL_BYTES = 4;
    static constexpr foundation::usize WEDGE_MESH = 0;
    static constexpr foundation::usize FLAT_MESH = 1;
    static constexpr foundation::usize FIN_MESH = 2;
    static constexpr foundation::usize DUPLICATE_MESH = 3;
    static constexpr foundation::usize NONMANIFOLD_MESH = 4;
    static constexpr foundation::usize MASKED_MESH = 5;
    static constexpr foundation::usize FAR_MESH = 6;

    foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES> WedgePositions{};
    foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES> FlatPositions{};
    foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES> FinPositions{};
    foundation::StaticArray<foundation::math::Vector3, DUPLICATE_VERTICES> DuplicatePositions{};
    foundation::StaticArray<foundation::math::Vector3, NONMANIFOLD_VERTICES> NonmanifoldPositions{};
    foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES> MaskedPositions{};
    foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES> FarPositions{};
    foundation::StaticArray<foundation::uint32, WEDGE_INDICES> WedgeIndices{{0, 1, 2, 1, 0, 3}};
    foundation::StaticArray<foundation::uint32, WEDGE_INDICES> DuplicateIndices{{0, 1, 2, 1, 0, 2}};
    foundation::StaticArray<foundation::uint32, NONMANIFOLD_INDICES> NonmanifoldIndices{{0, 1, 2, 1, 0, 3, 0, 1, 4}};
    foundation::StaticArray<foundation::uint8, TEXEL_BYTES> Texel{{255, 255, 255, 255}};
    foundation::uint32 MaskedBinding = 0;
    foundation::StaticArray<RenderGraphMesh, MESH_COUNT> Meshes{};
    foundation::StaticArray<RenderGraphItem, ITEM_COUNT> Items{};
    SceneShaderMaterial MaskedMaterial;
    SceneShaderInputs Inputs;

    /// Corner A, B, C or D (0 to 3) of the wedge moved by offsetWorld, as the fixture shader computes it.
    static foundation::math::Vector3 GetWedgeCorner(foundation::math::Vector3 offsetWorld, foundation::uint32 corner)
    {
        constexpr foundation::float32 HALF = EDGE_HIT_EDGE_HALF_LENGTH;
        constexpr foundation::float32 OPPOSITE = EDGE_HIT_OPPOSITE_DISTANCE;
        constexpr foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES> CORNERS{
            {{-HALF, 0, 0}, {HALF, 0, 0}, {0, OPPOSITE, 0}, {0, 0, OPPOSITE}}};
        return offsetWorld + CORNERS[corner];
    }

    EdgeHitScene()
    {
        const auto fillWedge = [](foundation::StaticArray<foundation::math::Vector3, WEDGE_VERTICES>& outPositions,
                                  foundation::math::Vector3 offsetWorld) {
            for (foundation::uint32 corner = 0; corner < WEDGE_VERTICES; ++corner)
            {
                outPositions[corner] = GetWedgeCorner(offsetWorld, corner);
            }
        };
        constexpr foundation::float32 OPPOSITE = EDGE_HIT_OPPOSITE_DISTANCE;
        fillWedge(WedgePositions, {});
        fillWedge(FlatPositions, {0, EDGE_HIT_FLAT_OFFSET_Y, 0});
        FlatPositions[3] = {0, EDGE_HIT_FLAT_OFFSET_Y - OPPOSITE, 0};
        fillWedge(FinPositions, {0, EDGE_HIT_FIN_OFFSET_Y, 0});
        FinPositions[3] = {0, EDGE_HIT_FIN_OFFSET_Y + EDGE_HIT_FIN_SECOND_Y, 0};
        for (foundation::uint32 corner = 0; corner < DUPLICATE_VERTICES; ++corner)
        {
            DuplicatePositions[corner] = GetWedgeCorner({0, EDGE_HIT_DUPLICATE_OFFSET_Y, 0}, corner);
        }
        for (foundation::uint32 corner = 0; corner < WEDGE_VERTICES; ++corner)
        {
            NonmanifoldPositions[corner] = GetWedgeCorner({0, EDGE_HIT_NONMANIFOLD_OFFSET_Y, 0}, corner);
        }
        NonmanifoldPositions[WEDGE_VERTICES] = {0, EDGE_HIT_NONMANIFOLD_OFFSET_Y, -OPPOSITE};
        fillWedge(MaskedPositions, {0, EDGE_HIT_MASKED_OFFSET_Y, 0});
        fillWedge(FarPositions, {EDGE_HIT_FAR_OFFSET_X, 0, 0});

        const auto setMesh = [this](foundation::usize mesh,
                                    const foundation::math::Vector3* positions,
                                    foundation::usize positionCount,
                                    const foundation::uint32* indices,
                                    foundation::usize indexCount) {
            Meshes[mesh].Geometry = {positions, positionCount, indices, indexCount};
        };
        setMesh(WEDGE_MESH, WedgePositions.GetData(), WEDGE_VERTICES, WedgeIndices.GetData(), WEDGE_INDICES);
        setMesh(FLAT_MESH, FlatPositions.GetData(), WEDGE_VERTICES, WedgeIndices.GetData(), WEDGE_INDICES);
        setMesh(FIN_MESH, FinPositions.GetData(), WEDGE_VERTICES, WedgeIndices.GetData(), WEDGE_INDICES);
        setMesh(DUPLICATE_MESH,
                DuplicatePositions.GetData(),
                DUPLICATE_VERTICES,
                DuplicateIndices.GetData(),
                WEDGE_INDICES);
        setMesh(NONMANIFOLD_MESH,
                NonmanifoldPositions.GetData(),
                NONMANIFOLD_VERTICES,
                NonmanifoldIndices.GetData(),
                NONMANIFOLD_INDICES);
        setMesh(MASKED_MESH, MaskedPositions.GetData(), WEDGE_VERTICES, WedgeIndices.GetData(), WEDGE_INDICES);
        setMesh(FAR_MESH, FarPositions.GetData(), WEDGE_VERTICES, WedgeIndices.GetData(), WEDGE_INDICES);
        Meshes[MASKED_MESH].MaterialBindings = {&MaskedBinding, 1};
        constexpr foundation::StaticArray<foundation::uint64, ITEM_COUNT> SOURCES{{EDGE_HIT_WEDGE_SOURCE,
                                                                                   EDGE_HIT_WEDGE_TWIN_SOURCE,
                                                                                   EDGE_HIT_FLAT_SOURCE,
                                                                                   EDGE_HIT_FIN_SOURCE,
                                                                                   EDGE_HIT_DUPLICATE_SOURCE,
                                                                                   EDGE_HIT_NONMANIFOLD_SOURCE,
                                                                                   EDGE_HIT_MASKED_SOURCE,
                                                                                   EDGE_HIT_FAR_SOURCE}};
        constexpr foundation::StaticArray<foundation::uint32, ITEM_COUNT> MESHES{
            {WEDGE_MESH, WEDGE_MESH, FLAT_MESH, FIN_MESH, DUPLICATE_MESH, NONMANIFOLD_MESH, MASKED_MESH, FAR_MESH}};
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
    EdgeHitScene(const EdgeHitScene&) = delete;
    EdgeHitScene& operator=(const EdgeHitScene&) = delete;
};

/// The CPU scene the renderer packs for the fixture's graph: the same triangles, instances, alpha modes and geometry
/// hierarchy, in packed order.
inline foundation::core::UniquePtr<internal::ReferenceJob> BuildEdgeHitReferenceScene(const EdgeHitScene& source)
{
    constexpr foundation::usize CPU_SCENE_BYTES = foundation::usize{1024} * 1024;
    RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    foundation::core::UniquePtr<internal::ReferenceJob> job;
    REQUIRE(internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, job) ==
            rhi::RasterStatus::Ready);
    REQUIRE(job.Get() != nullptr);
    return job;
}

/// The ordinal-th triangle of `scene`, in packed order, whose corners equal a, b and c bit for bit in any order, or
/// EDGE_HIT_NO_SEED: the fixture shader's FindEdgeHitCaseTriangle.
inline foundation::uint32 FindEdgeHitCaseTriangle(const internal::ReferenceSceneData& scene,
                                                  foundation::math::Vector3 a,
                                                  foundation::math::Vector3 b,
                                                  foundation::math::Vector3 c,
                                                  foundation::uint32 ordinal)
{
    foundation::uint32 remaining = ordinal;
    for (foundation::usize index = 0; index < scene.Triangles.GetSize() && index < EDGE_HIT_TRIANGLE_SCAN_LIMIT;
         ++index)
    {
        const internal::ReferenceTriangle& triangle = scene.Triangles[index];
        if (internal::FindWaveTriangleCorner(triangle, a) == internal::WAVE_NO_TRIANGLE_CORNER ||
            internal::FindWaveTriangleCorner(triangle, b) == internal::WAVE_NO_TRIANGLE_CORNER ||
            internal::FindWaveTriangleCorner(triangle, c) == internal::WAVE_NO_TRIANGLE_CORNER)
        {
            continue;
        }
        if (remaining == 0)
        {
            return static_cast<foundation::uint32>(index);
        }
        --remaining;
    }
    return EDGE_HIT_NO_SEED;
}

/// What a fixture case requests and what it must return.
struct EdgeHitCase final
{
    internal::EdgeHitRequest Request{};
    internal::EdgeHitStatus Expected = internal::EdgeHitStatus::Invalid;
    /// Faces of a Ready result: 1 for a knife edge, 2 for a wedge.
    foundation::uint32 ExpectedFaces = 0;
};

/// The fixture shader's request for case `index` on `scene`, in binary32 as the shader computes it, with the status
/// edge_hit_cases.h documents. UTD_POINT takes its point from the CPU EvaluateUtdEdgeField.
inline EdgeHitCase MakeEdgeHitCase(const internal::ReferenceSceneData& scene,
                                   const internal::EdgeHitGeneration& generation,
                                   foundation::uint32 index)
{
    using foundation::float32;
    using foundation::uint32;
    using foundation::math::Vector3;
    using Status = internal::EdgeHitStatus;
    constexpr uint32 INVALID_CORNER = 3;
    constexpr uint32 ISOLATED_STACK_CAPACITY = 1;
    constexpr foundation::uint32 NAN_BITS = 0x7fc00000U;
    EdgeHitCase result;
    result.Request.Generation = generation;

    Vector3 offsetWorld{};
    if (index == EDGE_HIT_CASE_FLAT)
    {
        offsetWorld.Y = EDGE_HIT_FLAT_OFFSET_Y;
    }
    else if (index == EDGE_HIT_CASE_FIN)
    {
        offsetWorld.Y = EDGE_HIT_FIN_OFFSET_Y;
    }
    else if (index == EDGE_HIT_CASE_DUPLICATE)
    {
        offsetWorld.Y = EDGE_HIT_DUPLICATE_OFFSET_Y;
    }
    else if (index == EDGE_HIT_CASE_NONMANIFOLD)
    {
        offsetWorld.Y = EDGE_HIT_NONMANIFOLD_OFFSET_Y;
    }
    else if (index == EDGE_HIT_CASE_MASKED)
    {
        offsetWorld.Y = EDGE_HIT_MASKED_OFFSET_Y;
    }
    else if (index == EDGE_HIT_CASE_FAR || index == EDGE_HIT_CASE_FAR_NEAR_LINE)
    {
        offsetWorld.X = EDGE_HIT_FAR_OFFSET_X;
    }
    const Vector3 aWorld = EdgeHitScene::GetWedgeCorner(offsetWorld, 0);
    const Vector3 bWorld = EdgeHitScene::GetWedgeCorner(offsetWorld, 1);
    const Vector3 cWorld = EdgeHitScene::GetWedgeCorner(offsetWorld, 2);
    const Vector3 dWorld = EdgeHitScene::GetWedgeCorner(offsetWorld, 3);
    Vector3 beginWorld = aWorld;
    Vector3 endWorld = bWorld;
    Vector3 thirdWorld = index == EDGE_HIT_CASE_OTHER_SEED ? dWorld : cWorld;
    if (index == EDGE_HIT_CASE_KNIFE)
    {
        beginWorld = bWorld;
        endWorld = cWorld;
        thirdWorld = aWorld;
    }
    const uint32 ordinal = index == EDGE_HIT_CASE_COINCIDENT ? 1 : 0;
    uint32 triangleIndex = FindEdgeHitCaseTriangle(scene, beginWorld, endWorld, thirdWorld, ordinal);
    uint32 beginCorner = internal::WAVE_NO_TRIANGLE_CORNER;
    uint32 endCorner = internal::WAVE_NO_TRIANGLE_CORNER;
    if (triangleIndex < scene.Triangles.GetSize())
    {
        beginCorner = internal::FindWaveTriangleCorner(scene.Triangles[triangleIndex], beginWorld);
        endCorner = internal::FindWaveTriangleCorner(scene.Triangles[triangleIndex], endWorld);
    }
    if (index == EDGE_HIT_CASE_REVERSED)
    {
        const uint32 swapped = beginCorner;
        beginCorner = endCorner;
        endCorner = swapped;
    }

    float32 alongX = static_cast<float32>(EDGE_HIT_INTERIOR_X);
    float32 acrossY = 0;
    if (index == EDGE_HIT_CASE_NEAR_LINE)
    {
        acrossY = static_cast<float32>(EDGE_HIT_NEAR_LINE_OFFSET);
    }
    else if (index == EDGE_HIT_CASE_OFF_LINE)
    {
        acrossY = static_cast<float32>(EDGE_HIT_OFF_LINE_OFFSET);
    }
    else if (index == EDGE_HIT_CASE_NEAR_OFF_LINE || index == EDGE_HIT_CASE_FAR_NEAR_LINE)
    {
        acrossY = static_cast<float32>(EDGE_HIT_NEAR_OFF_LINE_OFFSET);
    }
    else if (index == EDGE_HIT_CASE_AT_BEGIN)
    {
        alongX = -EDGE_HIT_EDGE_HALF_LENGTH;
    }
    else if (index == EDGE_HIT_CASE_NEAR_BEGIN)
    {
        alongX = static_cast<float32>(EDGE_HIT_NEAR_BEGIN_X);
    }
    else if (index == EDGE_HIT_CASE_NEAR_END)
    {
        alongX = static_cast<float32>(EDGE_HIT_NEAR_END_X);
    }
    else if (index == EDGE_HIT_CASE_PAST_END)
    {
        alongX = static_cast<float32>(EDGE_HIT_PAST_END_X);
    }
    else if (index == EDGE_HIT_CASE_BEFORE_BEGIN)
    {
        alongX = static_cast<float32>(EDGE_HIT_BEFORE_BEGIN_X);
    }
    Vector3 pointWorld = offsetWorld + Vector3{alongX, acrossY, 0};
    if (index == EDGE_HIT_CASE_KNIFE)
    {
        pointWorld = (bWorld + cWorld) * .5F;
    }
    if (index == EDGE_HIT_CASE_NAN_POINT)
    {
        pointWorld.X = std::bit_cast<float32>(NAN_BITS);
    }
    if (index == EDGE_HIT_CASE_UTD_POINT)
    {
        const auto widen = [](Vector3 value) {
            return foundation::math::Vector3d{static_cast<foundation::float64>(value.X),
                                              static_cast<foundation::float64>(value.Y),
                                              static_cast<foundation::float64>(value.Z)};
        };
        internal::UtdEdge edge;
        REQUIRE(internal::TryMakeUtdEdge(widen(aWorld), widen(bWorld), widen(cWorld), widen(dWorld), 2, edge) == true);
        const internal::UtdEdgeField field =
            internal::EvaluateUtdEdgeField(edge,
                                           {EDGE_HIT_UTD_SOURCE_X, EDGE_HIT_UTD_SOURCE_Y, EDGE_HIT_UTD_SOURCE_Z},
                                           {EDGE_HIT_UTD_RECEIVER_X, EDGE_HIT_UTD_RECEIVER_Y, EDGE_HIT_UTD_RECEIVER_Z},
                                           EDGE_HIT_UTD_WAVELENGTH);
        REQUIRE(field.IsDiffracting == true);
        pointWorld = {static_cast<float32>(field.PointWorld.X),
                      static_cast<float32>(field.PointWorld.Y),
                      static_cast<float32>(field.PointWorld.Z)};
    }

    uint32 stackCapacity = internal::EDGE_HIT_STACK_CAPACITY;
    if (index == EDGE_HIT_CASE_CAPACITY)
    {
        stackCapacity = ISOLATED_STACK_CAPACITY;
    }
    else if (index == EDGE_HIT_CASE_ZERO_CAPACITY)
    {
        stackCapacity = 0;
    }
    if (index == EDGE_HIT_CASE_BAD_TRIANGLE)
    {
        triangleIndex = static_cast<uint32>(scene.Triangles.GetSize());
    }
    else if (index == EDGE_HIT_CASE_BAD_CORNER)
    {
        endCorner = INVALID_CORNER;
    }
    else if (index == EDGE_HIT_CASE_SAME_CORNER)
    {
        endCorner = beginCorner;
    }
    result.Request.TriangleIndex = triangleIndex;
    result.Request.BeginCorner = beginCorner;
    result.Request.EndCorner = endCorner;
    result.Request.PointWorld = pointWorld;
    result.Request.StackCapacity = stackCapacity;

    switch (index)
    {
        case EDGE_HIT_CASE_INTERIOR:
        case EDGE_HIT_CASE_REVERSED:
        case EDGE_HIT_CASE_OTHER_SEED:
        case EDGE_HIT_CASE_COINCIDENT:
        case EDGE_HIT_CASE_NEAR_LINE:
        case EDGE_HIT_CASE_FAR:
        case EDGE_HIT_CASE_FAR_NEAR_LINE:
        case EDGE_HIT_CASE_UTD_POINT:
        case EDGE_HIT_CASE_DEFAULT_STACK:
            result.Expected = Status::Ready;
            result.ExpectedFaces = 2;
            break;
        case EDGE_HIT_CASE_KNIFE:
            result.Expected = Status::Ready;
            result.ExpectedFaces = 1;
            break;
        case EDGE_HIT_CASE_AT_BEGIN:
        case EDGE_HIT_CASE_NEAR_BEGIN:
        case EDGE_HIT_CASE_NEAR_END:
        case EDGE_HIT_CASE_FLAT:
        case EDGE_HIT_CASE_FIN:
        case EDGE_HIT_CASE_DUPLICATE:
        case EDGE_HIT_CASE_NONMANIFOLD:
        case EDGE_HIT_CASE_MASKED:
            result.Expected = Status::Unsupported;
            break;
        case EDGE_HIT_CASE_CAPACITY:
            result.Expected = Status::Capacity;
            break;
        default:
            result.Expected = Status::Invalid;
            break;
    }
    return result;
}
} // namespace ludus::graphics::renderer::testing
