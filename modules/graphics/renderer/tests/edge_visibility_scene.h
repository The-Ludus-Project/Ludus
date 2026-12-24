#pragma once

// The scene, cases and CPU answers of the edge visibility fixture (edge_visibility_cases.luslh, issue 3942), shared by
// the CPU twin tests and the GPU parity test. A right-angle wedge, a knife edge drawn by two coincident instances, an
// edge touched by another surface and a T-junction stand among a sensor screen, a light panel, opaque and alpha-masked
// blockers and a sheet 5 cm from a face. Every case is one leg between an edge point and a light or the screen. The
// host writes the cases into one mesh's texture coordinates, so both sides read the same floats. Test-only.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "../src/internal/scene_edge_hit.h"
#include "../src/internal/scene_edge_visibility.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "edge_visibility_cases.luslh"
#include "scene_query_oracle.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::graphics::renderer::testing
{
/// The fixture's meshes, in item order. An item's SourceId is its position plus one.
enum class EdgeVisibilityPart : foundation::uint8
{
    Wedge,       ///< Faces in z = 0 (y >= 0) and y = 0 (z >= 0) that meet along x in [-1, 1].
    Screen,      ///< The sensor's surface in z = -4.
    Panel,       ///< A mesh light's surface in y = -4.
    Blocker,     ///< Opaque, in z = -2.
    CoveredMask, ///< Alpha masked with full coverage, in z = -2.
    HoleMask,    ///< Alpha masked without coverage, in z = -2.
    TieHole,     ///< Alpha masked without coverage, coincident with TieOpaque.
    TieOpaque,   ///< Opaque, in z = -2.
    Sheet,       ///< Parallel to the wedge's first face, 5 cm in front of it, over x in [-0.9, -0.4].
    Knife,       ///< One face above the line y = 6.
    KnifeTwin,   ///< The same face, drawn by another instance.
    Touched,     ///< One face above the line y = 8.
    Touching,    ///< Crosses Touched's edge at x = 0.4.
    Split,       ///< One face above the line y = 10 and two below that split its edge at x = 0.
    Count,
};
inline constexpr foundation::usize EDGE_VISIBILITY_PARTS = static_cast<foundation::usize>(EdgeVisibilityPart::Count);
/// Where the fixture stands in the world: every local position p is at OffsetWorld + p * Scale, in binary32.
struct EdgeVisibilityPlacement final
{
    foundation::float32 Scale = 1;
    foundation::math::Vector3 OffsetWorld{};

    [[nodiscard]] foundation::math::Vector3 Place(foundation::math::Vector3 local) const noexcept
    {
        return OffsetWorld + local * Scale;
    }
};

/// Borrowed by the meshes, items and inputs it builds; neither copyable nor movable.
struct EdgeVisibilityScene final
{
    static constexpr foundation::usize TRIANGLE_CORNERS = 3;
    static constexpr foundation::usize PART_VERTICES = 9;
    static constexpr foundation::usize DATA_VERTICES =
        foundation::usize{EDGE_VISIBILITY_CASE_CAPACITY} * EDGE_VISIBILITY_CASE_TRIANGLES * TRIANGLE_CORNERS;
    static constexpr foundation::usize MESH_COUNT = EDGE_VISIBILITY_PARTS + 1;
    static constexpr foundation::usize TEXEL_BYTES = 4;
    using PartPositions = foundation::StaticArray<foundation::math::Vector3, PART_VERTICES>;
    using PartColors = foundation::StaticArray<foundation::math::Vector4, PART_VERTICES>;

    EdgeVisibilityPlacement Placement;
    foundation::StaticArray<PartPositions, EDGE_VISIBILITY_PARTS> Positions{};
    foundation::StaticArray<PartColors, EDGE_VISIBILITY_PARTS> Colors{};
    foundation::StaticArray<foundation::math::Vector3, DATA_VERTICES> DataPositions{};
    /// The encoded cases (WriteCase), two floats per vertex.
    foundation::StaticArray<foundation::math::Vector2, DATA_VERTICES> DataTexcoords{};
    foundation::StaticArray<foundation::uint32, DATA_VERTICES> Indices{};
    foundation::StaticArray<foundation::uint8, TEXEL_BYTES> Texel{{255, 255, 255, 255}};
    foundation::uint32 MaskedBinding = 0;
    foundation::StaticArray<RenderGraphMesh, MESH_COUNT> Meshes{};
    foundation::StaticArray<RenderGraphItem, MESH_COUNT> Items{};
    SceneShaderMaterial MaskedMaterial;
    SceneShaderInputs Inputs;

    explicit EdgeVisibilityScene(const EdgeVisibilityPlacement& placement) : Placement(placement)
    {
        for (foundation::usize index = 0; index < DATA_VERTICES; ++index)
        {
            Indices[index] = static_cast<foundation::uint32>(index);
        }
        const auto setPart = [this](EdgeVisibilityPart part, foundation::usize count, const PartPositions& local) {
            const foundation::usize index = static_cast<foundation::usize>(part);
            const bool isMasked = part == EdgeVisibilityPart::CoveredMask || part == EdgeVisibilityPart::HoleMask ||
                                  part == EdgeVisibilityPart::TieHole;
            const foundation::float32 alpha = part == EdgeVisibilityPart::CoveredMask || isMasked == false ? 1.0F : 0;
            for (foundation::usize vertex = 0; vertex < count; ++vertex)
            {
                Positions[index][vertex] = Placement.Place(local[vertex]);
                Colors[index][vertex] = {1, 1, 1, alpha};
            }
            Meshes[index].Geometry = {Positions[index].GetData(), count, Indices.GetData(), count};
            Meshes[index].Geometry.Colors = {Colors[index].GetData(), count};
            if (isMasked == true)
            {
                Meshes[index].MaterialBindings = {&MaskedBinding, 1};
            }
        };
        // A small triangle in z = -2 around a leg that aims at (x, y, -2).
        const auto makeBlocker = [](foundation::float32 x, foundation::float32 y) {
            constexpr foundation::float32 RADIUS = .15F;
            constexpr foundation::float32 PLANE_Z = -2;
            return PartPositions{
                {{x - RADIUS, y - RADIUS, PLANE_Z}, {x + RADIUS, y - RADIUS, PLANE_Z}, {x, y + RADIUS, PLANE_Z}}};
        };
        constexpr foundation::usize ONE = TRIANGLE_CORNERS;
        constexpr foundation::usize TWO = 2 * TRIANGLE_CORNERS;
        constexpr foundation::usize THREE = 3 * TRIANGLE_CORNERS;
        const PartPositions knife{{{-1, 6, 0}, {1, 6, 0}, {0, 7, 0}}};
        setPart(EdgeVisibilityPart::Wedge, TWO, {{{-1, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}}});
        setPart(EdgeVisibilityPart::Screen, ONE, {{{-6, -6, -4}, {6, -6, -4}, {0, 6, -4}}});
        setPart(EdgeVisibilityPart::Panel, ONE, {{{-2, -4, -2}, {2, -4, -2}, {0, -4, 2}}});
        setPart(EdgeVisibilityPart::Blocker, ONE, makeBlocker(BLOCKER_X, BLOCKER_Y));
        setPart(EdgeVisibilityPart::CoveredMask, ONE, makeBlocker(COVERED_X, COVERED_Y));
        setPart(EdgeVisibilityPart::HoleMask, ONE, makeBlocker(HOLE_X, HOLE_Y));
        setPart(EdgeVisibilityPart::TieHole, ONE, makeBlocker(TIE_X, TIE_Y));
        setPart(EdgeVisibilityPart::TieOpaque, ONE, makeBlocker(TIE_X, TIE_Y));
        setPart(EdgeVisibilityPart::Sheet, ONE, {{{-.9F, -.3F, -.05F}, {-.4F, -.3F, -.05F}, {-.65F, .3F, -.05F}}});
        setPart(EdgeVisibilityPart::Knife, ONE, knife);
        setPart(EdgeVisibilityPart::KnifeTwin, ONE, knife);
        setPart(EdgeVisibilityPart::Touched, ONE, {{{-1, 8, 0}, {1, 8, 0}, {0, 9, 0}}});
        setPart(EdgeVisibilityPart::Touching, ONE, {{{TOUCH_X, 7, -1}, {TOUCH_X, 9, -1}, {TOUCH_X, 8, 1}}});
        setPart(EdgeVisibilityPart::Split,
                THREE,
                {{{-1, 10, 0},
                  {1, 10, 0},
                  {0, 11, 0},
                  {0, 10, 0},
                  {-1, 10, 0},
                  {-.5F, 9.5F, 0},
                  {1, 10, 0},
                  {0, 10, 0},
                  {.5F, 9.5F, 0}}});
        for (foundation::usize triangle = 0; triangle < DATA_VERTICES / TRIANGLE_CORNERS; ++triangle)
        {
            // Clear of every leg, and small enough that no leg can cross it.
            constexpr foundation::float32 SIZE = .01F;
            const foundation::math::Vector3 origin{5, 5, static_cast<foundation::float32>(triangle) * SIZE};
            const foundation::usize first = triangle * TRIANGLE_CORNERS;
            DataPositions[first] = Placement.Place(origin);
            DataPositions[first + 1] = Placement.Place(origin + foundation::math::Vector3{SIZE, 0, 0});
            DataPositions[first + 2] = Placement.Place(origin + foundation::math::Vector3{0, SIZE, 0});
        }
        Meshes[EDGE_VISIBILITY_PARTS].Geometry = {DataPositions.GetData(),
                                                  DATA_VERTICES,
                                                  Indices.GetData(),
                                                  DATA_VERTICES,
                                                  DataTexcoords.GetData()};
        for (foundation::usize item = 0; item < MESH_COUNT; ++item)
        {
            Items[item].SourceId = item == EDGE_VISIBILITY_PARTS ? EDGE_VISIBILITY_DATA_SOURCE : item + 1;
            Items[item].MeshIndex = static_cast<foundation::uint32>(item);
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
    EdgeVisibilityScene(const EdgeVisibilityScene&) = delete;
    EdgeVisibilityScene& operator=(const EdgeVisibilityScene&) = delete;

    /// Centers of the blockers in the plane z = -2.
    static constexpr foundation::float32 BLOCKER_X = .9F;
    static constexpr foundation::float32 BLOCKER_Y = -1;
    static constexpr foundation::float32 COVERED_X = -.6F;
    static constexpr foundation::float32 COVERED_Y = -1;
    static constexpr foundation::float32 HOLE_X = .25F;
    static constexpr foundation::float32 HOLE_Y = -1.5F;
    static constexpr foundation::float32 TIE_X = .1F;
    static constexpr foundation::float32 TIE_Y = -.4F;
    /// Where Touching crosses the edge of Touched.
    static constexpr foundation::float32 TOUCH_X = .4F;
};

/// The CPU scene the renderer packs for the fixture's graph: the same triangles, instances, alpha modes and geometry
/// hierarchy, in packed order.
inline foundation::core::UniquePtr<internal::ReferenceJob>
BuildEdgeVisibilityReferenceScene(const EdgeVisibilityScene& source)
{
    constexpr foundation::usize CPU_SCENE_BYTES = foundation::usize{4} * 1024 * 1024;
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

/// A leg's answer: the SceneQuery value, the failure reason and the visibility queries that it charges.
struct EdgeVisibilityAnswer final
{
    foundation::uint32 Query = EDGE_VISIBILITY_QUERY_FAILURE;
    foundation::uint32 Reason = LUDUS_SCENE_FAILURE_UNSPECIFIED;
    foundation::uint32 VisibilityQueries = 0;

    static constexpr foundation::uint32 EDGE_VISIBILITY_QUERY_FAILURE = 2;
    [[nodiscard]] friend constexpr bool operator==(const EdgeVisibilityAnswer&, const EdgeVisibilityAnswer&) = default;
};
/// SceneQuery's values (scene_shader.slang).
inline constexpr foundation::uint32 EDGE_VISIBILITY_MISS = 0;
inline constexpr foundation::uint32 EDGE_VISIBILITY_SURFACE = 1;
inline constexpr foundation::uint32 EDGE_VISIBILITY_FAILURE = EdgeVisibilityAnswer::EDGE_VISIBILITY_QUERY_FAILURE;
/// A clear and a blocked leg, each charged once.
inline constexpr EdgeVisibilityAnswer EDGE_VISIBILITY_CLEAR{EDGE_VISIBILITY_MISS, 0, 1};
inline constexpr EdgeVisibilityAnswer EDGE_VISIBILITY_BLOCKED{EDGE_VISIBILITY_SURFACE, 0, 1};
/// A leg rejected before its trace, which charges nothing.
[[nodiscard]] constexpr EdgeVisibilityAnswer MakeEdgeVisibilityRejection(foundation::uint32 reason) noexcept
{
    return {EDGE_VISIBILITY_FAILURE, reason, 0};
}

/// One authored case, in the fixture's local space.
struct EdgeVisibilityCase final
{
    std::string_view Name;
    foundation::uint32 Leg = EDGE_VISIBILITY_LEG_INCIDENT;
    EdgeVisibilityAnswer Expected{};
    /// The edge: a triangle of Part and its local end positions.
    EdgeVisibilityPart Part = EdgeVisibilityPart::Wedge;
    foundation::uint32 Primitive = 0;
    foundation::math::Vector3 Begin{-1, 0, 0};
    foundation::math::Vector3 End{1, 0, 0};
    foundation::math::Vector3 Point{.25F, 0, 0};
    /// The other endpoint: a finite light's position, or the receiver's position on ReceiverPart.
    foundation::math::Vector3 Endpoint{};
    /// The part that carries a mesh light's sample; Count for a point light.
    EdgeVisibilityPart LightPart = EdgeVisibilityPart::Count;
    /// The light sample's direction. A finite light must not depend on it.
    foundation::math::Vector3 Direction{};
    bool IsInfinite = false;
    EdgeVisibilityPart ReceiverPart = EdgeVisibilityPart::Screen;
    foundation::uint32 Edit = EDGE_VISIBILITY_EDIT_NONE;
    /// EDIT_POINT's distance in local units.
    foundation::float32 EditDistance = 0;
    foundation::uint32 State = EDGE_VISIBILITY_STATE_FRESH;
    bool HasSample = true;
    /// Replace the light's or the receiver's triangle by an index past the scene.
    bool HasBadTriangle = false;
    /// The expectation depends on the distance between the geometry and the world origin.
    bool IsOriginOnly = false;
};

/// A case's floats, as the shader reads them.
using EdgeVisibilityCaseWords = foundation::StaticArray<foundation::float32, EDGE_VISIBILITY_CASE_FLOATS>;

/// The packed index of one triangle of a part.
inline foundation::uint32 FindEdgeVisibilityTriangle(const internal::ReferenceSceneData& scene,
                                                     EdgeVisibilityPart part,
                                                     foundation::uint32 primitive)
{
    const foundation::uint64 source = static_cast<foundation::uint64>(part) + 1;
    for (foundation::usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        if (scene.Triangles[index].ShaderSourceId == source && scene.Triangles[index].Primitive == primitive)
        {
            return static_cast<foundation::uint32>(index);
        }
    }
    FAIL("The fixture lost a triangle");
    return internal::EDGE_HIT_NO_TRIANGLE;
}
/// Barycentric weights of a triangle's second and third corner at a point of its plane.
inline foundation::math::Vector2 ComputeEdgeVisibilityBarycentric(const internal::ReferenceTriangle& triangle,
                                                                  foundation::math::Vector3 pointWorld)
{
    const foundation::math::Vector3 first = triangle.Positions[1] - triangle.Positions[0];
    const foundation::math::Vector3 second = triangle.Positions[2] - triangle.Positions[0];
    const foundation::math::Vector3 offset = pointWorld - triangle.Positions[0];
    const foundation::math::Vector3 normal = foundation::math::Cross(first, second);
    const foundation::float32 scale = 1 / foundation::math::Dot(normal, normal);
    return {foundation::math::Dot(normal, foundation::math::Cross(offset, second)) * scale,
            foundation::math::Dot(normal, foundation::math::Cross(first, offset)) * scale};
}
/// Encode a case for a placed scene.
inline EdgeVisibilityCaseWords EncodeEdgeVisibilityCase(const internal::ReferenceSceneData& scene,
                                                        const EdgeVisibilityPlacement& placement,
                                                        const EdgeVisibilityCase& source)
{
    using foundation::float32;
    using foundation::uint32;
    using foundation::math::Vector3;
    constexpr float32 NO_TRIANGLE = -1;
    constexpr uint32 BAD_TRIANGLE = 1U << 20U;
    EdgeVisibilityCaseWords words{};
    const auto setVector = [&words](foundation::usize word, Vector3 value) {
        words[word] = value.X;
        words[word + 1] = value.Y;
        words[word + 2] = value.Z;
    };
    const auto setInteger = [&words](foundation::usize word, uint32 value) {
        words[word] = static_cast<float32>(value);
    };
    const uint32 seed = FindEdgeVisibilityTriangle(scene, source.Part, source.Primitive);
    const uint32 beginCorner = internal::FindWaveTriangleCorner(scene.Triangles[seed], placement.Place(source.Begin));
    const uint32 endCorner = internal::FindWaveTriangleCorner(scene.Triangles[seed], placement.Place(source.End));
    REQUIRE(beginCorner != internal::WAVE_NO_TRIANGLE_CORNER);
    REQUIRE(endCorner != internal::WAVE_NO_TRIANGLE_CORNER);
    setInteger(EDGE_VISIBILITY_WORD_LEG, source.Leg);
    setInteger(EDGE_VISIBILITY_WORD_EDIT, source.Edit);
    setInteger(EDGE_VISIBILITY_WORD_SEED, seed);
    setInteger(EDGE_VISIBILITY_WORD_BEGIN_CORNER, beginCorner);
    setInteger(EDGE_VISIBILITY_WORD_END_CORNER, endCorner);
    setVector(EDGE_VISIBILITY_WORD_POINT, placement.Place(source.Point));
    setInteger(EDGE_VISIBILITY_WORD_IS_FINITE, source.IsInfinite == true ? 0 : 1);
    setVector(EDGE_VISIBILITY_WORD_LIGHT_POSITION, placement.Place(source.Endpoint));
    setVector(EDGE_VISIBILITY_WORD_LIGHT_DIRECTION, source.Direction);
    words[EDGE_VISIBILITY_WORD_LIGHT_TRIANGLE] = NO_TRIANGLE;
    if (source.LightPart != EdgeVisibilityPart::Count)
    {
        setInteger(EDGE_VISIBILITY_WORD_LIGHT_TRIANGLE,
                   source.HasBadTriangle == true ? BAD_TRIANGLE
                                                 : FindEdgeVisibilityTriangle(scene, source.LightPart, 0));
    }
    const uint32 receiver = FindEdgeVisibilityTriangle(scene, source.ReceiverPart, 0);
    setInteger(EDGE_VISIBILITY_WORD_RECEIVER_TRIANGLE, source.HasBadTriangle == true ? BAD_TRIANGLE : receiver);
    if (source.Leg == EDGE_VISIBILITY_LEG_SENSOR)
    {
        const foundation::math::Vector2 barycentric =
            ComputeEdgeVisibilityBarycentric(scene.Triangles[receiver], placement.Place(source.Endpoint));
        words[EDGE_VISIBILITY_WORD_RECEIVER_BARYCENTRIC] = barycentric.X;
        words[EDGE_VISIBILITY_WORD_RECEIVER_BARYCENTRIC + 1] = barycentric.Y;
    }
    setInteger(EDGE_VISIBILITY_WORD_STATE, source.State);
    setInteger(EDGE_VISIBILITY_WORD_HAS_SAMPLE, source.HasSample == true ? 1 : 0);
    if (source.Edit == EDGE_VISIBILITY_EDIT_OTHER_FACE)
    {
        // The triangle a forged identity would hide.
        setInteger(EDGE_VISIBILITY_WORD_OPERAND, FindEdgeVisibilityTriangle(scene, EdgeVisibilityPart::Blocker, 0));
    }
    else
    {
        words[EDGE_VISIBILITY_WORD_OPERAND] = source.EditDistance * placement.Scale;
    }
    setInteger(EDGE_VISIBILITY_WORD_USED, 1);
    return words;
}
/// Store an encoded case in the scene's data mesh.
inline void
WriteEdgeVisibilityCase(const EdgeVisibilityCaseWords& words, foundation::usize index, EdgeVisibilityScene& inoutScene)
{
    constexpr foundation::usize CASE_VERTICES = EDGE_VISIBILITY_CASE_FLOATS / 2;
    for (foundation::usize vertex = 0; vertex < CASE_VERTICES; ++vertex)
    {
        inoutScene.DataTexcoords[index * CASE_VERTICES + vertex] = {words[vertex * 2], words[vertex * 2 + 1]};
    }
}

/// What the CPU answers for one encoded case.
struct EdgeVisibilityResult final
{
    internal::EdgeHitStatus Construction = internal::EdgeHitStatus::Invalid;
    internal::EdgeHit Edge{};
    EdgeVisibilityAnswer Answer{};
};
/// Apply a case's edit to its EdgeHit, as the fixture shader's EditEdgeHit.
inline void EditEdgeVisibilityHit(const EdgeVisibilityCaseWords& words, internal::EdgeHit& inoutEdgeHit)
{
    using foundation::uint32;
    const uint32 edit = static_cast<uint32>(words[EDGE_VISIBILITY_WORD_EDIT]);
    const foundation::float32 operand = words[EDGE_VISIBILITY_WORD_OPERAND];
    constexpr uint32 CORNER_INDEX_SUM = 3;
    const uint32 seed = inoutEdgeHit.SeedTriangleIndex;
    if (edit == EDGE_VISIBILITY_EDIT_CLEARED)
    {
        inoutEdgeHit = {};
    }
    else if (edit == EDGE_VISIBILITY_EDIT_GENERATION)
    {
        inoutEdgeHit.Generation[0] ^= 1U;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_INSTANCE)
    {
        inoutEdgeHit.InstanceIndex += 1;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_OTHER_FACE)
    {
        const uint32 other = static_cast<uint32>(operand);
        inoutEdgeHit.TriangleIndices = {{foundation::math::Min(seed, other), foundation::math::Max(seed, other)}};
        inoutEdgeHit.FaceCount = 2;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_DROPPED_FACE)
    {
        inoutEdgeHit.TriangleIndices = {{seed, internal::EDGE_HIT_NO_TRIANGLE}};
        inoutEdgeHit.FaceCount = 1;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_SWAPPED_FACES)
    {
        const internal::EdgeHitFaces faces = inoutEdgeHit.TriangleIndices;
        inoutEdgeHit.TriangleIndices = {{faces[1], faces[0]}};
    }
    else if (edit == EDGE_VISIBILITY_EDIT_CORNER)
    {
        inoutEdgeHit.EndCorner = CORNER_INDEX_SUM - inoutEdgeHit.BeginCorner - inoutEdgeHit.EndCorner;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_POINT)
    {
        inoutEdgeHit.PositionWorld.Y += operand;
    }
    else if (edit == EDGE_VISIBILITY_EDIT_ERROR)
    {
        inoutEdgeHit.PositionErrorWorld = {};
    }
}
/// The CPU answer to an encoded case: the twin builds the EdgeHit and the segment, and the independent float64 scan of
/// every triangle (TraceSceneQueryOracle) classifies it. receiverWorld is the receiver's reconstructed position.
inline EdgeVisibilityResult EvaluateEdgeVisibilityCase(const internal::ReferenceSceneData& scene,
                                                       const internal::EdgeHitGeneration& generation,
                                                       const EdgeVisibilityCaseWords& words,
                                                       foundation::math::Vector3 receiverWorld)
{
    using foundation::uint32;
    using foundation::math::Vector3;
    const auto getInteger = [&words](foundation::usize word) {
        return words[word] < 0 ? internal::EDGE_HIT_NO_TRIANGLE : static_cast<uint32>(words[word]);
    };
    const auto getVector = [&words](foundation::usize word) {
        return Vector3{words[word], words[word + 1], words[word + 2]};
    };
    EdgeVisibilityResult result;
    const internal::EdgeHitRequest request
    {
        .Generation = generation,
        .TriangleIndex = getInteger(EDGE_VISIBILITY_WORD_SEED),
        .BeginCorner = getInteger(EDGE_VISIBILITY_WORD_BEGIN_CORNER),
        .EndCorner = getInteger(EDGE_VISIBILITY_WORD_END_CORNER),
        .PointWorld = getVector(EDGE_VISIBILITY_WORD_POINT),
    };
    internal::EdgeHitSearchCost cost;
    result.Construction = internal::MakeEdgeHit(scene, request, result.Edge, cost);
    EditEdgeVisibilityHit(words, result.Edge);

    const uint32 leg = getInteger(EDGE_VISIBILITY_WORD_LEG);
    const uint32 state = getInteger(EDGE_VISIBILITY_WORD_STATE);
    // The checks shared with every visibility query, in their order.
    if (state == EDGE_VISIBILITY_STATE_FAILED)
    {
        result.Answer = MakeEdgeVisibilityRejection(EDGE_VISIBILITY_AUTHORED_REASON);
        return result;
    }
    if (leg != EDGE_VISIBILITY_LEG_SENSOR && getInteger(EDGE_VISIBILITY_WORD_HAS_SAMPLE) == 0)
    {
        result.Answer = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
        return result;
    }
    if (state == EDGE_VISIBILITY_STATE_SPENT)
    {
        result.Answer = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return result;
    }
    internal::EdgeVisibilitySegment segment;
    internal::EdgeVisibilityStatus status = internal::EdgeVisibilityStatus::InvalidArgument;
    if (leg == EDGE_VISIBILITY_LEG_SENSOR)
    {
        const internal::EdgeVisibilityReceiver receiver
        {
            .PositionWorld = receiverWorld,
            .TriangleIndex = getInteger(EDGE_VISIBILITY_WORD_RECEIVER_TRIANGLE),
        };
        status = internal::MakeEdgeReceiverSegment(scene, generation, receiver, result.Edge, segment);
    }
    else
    {
        const internal::EdgeVisibilityLight light
        {
            .PositionWorld = getVector(EDGE_VISIBILITY_WORD_LIGHT_POSITION),
            .DirectionWorld = getVector(EDGE_VISIBILITY_WORD_LIGHT_DIRECTION),
            .TriangleIndex = getInteger(EDGE_VISIBILITY_WORD_LIGHT_TRIANGLE),
            .HasFiniteEndpoint = getInteger(EDGE_VISIBILITY_WORD_IS_FINITE) == 1,
        };
        status = internal::MakeEdgeLightSegment(scene, generation, result.Edge, light, segment);
    }
    if (status != internal::EdgeVisibilityStatus::Ready)
    {
        result.Answer = MakeEdgeVisibilityRejection(static_cast<uint32>(status));
        return result;
    }
    const SceneQueryOracleRay ray
    {
        .OriginWorld = {static_cast<foundation::float64>(segment.OriginWorld.X),
                        static_cast<foundation::float64>(segment.OriginWorld.Y),
                        static_cast<foundation::float64>(segment.OriginWorld.Z)},
        .DirectionWorld = segment.DirectionWorld,
        .MinimumDistanceWorld = 0,
        .MaximumDistanceWorld = segment.MaximumDistanceWorld,
    };
    const SceneQueryOracleHit hit = TraceSceneQueryOracle(scene, ray, segment.ExcludedTriangles, true);
    result.Answer = hit.Triangle == SCENE_QUERY_ORACLE_NO_TRIANGLE ? EDGE_VISIBILITY_CLEAR : EDGE_VISIBILITY_BLOCKED;
    return result;
}
/// The receiver's position as GetSurfaceHit rebuilds it, for a case the shader does not run.
inline foundation::math::Vector3 ComputeEdgeVisibilityReceiver(const internal::ReferenceSceneData& scene,
                                                               const EdgeVisibilityCaseWords& words)
{
    const foundation::uint32 index = static_cast<foundation::uint32>(words[EDGE_VISIBILITY_WORD_RECEIVER_TRIANGLE]);
    if (index >= scene.Triangles.GetSize())
    {
        return {};
    }
    const internal::ReferenceTriangle& triangle = scene.Triangles[index];
    const foundation::float32 u = words[EDGE_VISIBILITY_WORD_RECEIVER_BARYCENTRIC];
    const foundation::float32 v = words[EDGE_VISIBILITY_WORD_RECEIVER_BARYCENTRIC + 1];
    return triangle.Positions[0] * (1 - u - v) + triangle.Positions[1] * u + triangle.Positions[2] * v;
}
/// The fixture's cases. "Sensor" legs start on the screen; the others start at the edge.
inline constexpr foundation::usize EDGE_VISIBILITY_CASES = 61;
static_assert(EDGE_VISIBILITY_CASES <= EDGE_VISIBILITY_CASE_CAPACITY);
using EdgeVisibilityCases = foundation::StaticArray<EdgeVisibilityCase, EDGE_VISIBILITY_CASES>;
inline EdgeVisibilityCases MakeEdgeVisibilityCases()
{
    return {{
        {
            .Name = "point light",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.5F, -1.5F, -3},
        },
        {
            .Name = "legacy point light",
            .Leg = EDGE_VISIBILITY_LEG_LEGACY,
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.5F, -1.5F, -3},
        },
        {
            .Name = "sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.5F, -1.5F, -4},
        },
        {
            .Name = "reversed corners",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Begin = {1, 0, 0},
            .End = {-1, 0, 0},
            .Endpoint = {.5F, -1.5F, -3},
        },
        {
            .Name = "other seed",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Primitive = 1,
            .Endpoint = {.5F, -1.5F, -3},
        },
        {
            .Name = "sensor from the other seed, reversed",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Primitive = 1,
            .Begin = {1, 0, 0},
            .End = {-1, 0, 0},
            .Endpoint = {.5F, -1.5F, -4},
        },
        {
            .Name = "mesh light",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.25F, -4, .5F},
            .LightPart = EdgeVisibilityPart::Panel,
        },
        {
            .Name = "legacy mesh light",
            .Leg = EDGE_VISIBILITY_LEG_LEGACY,
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.25F, -4, .5F},
            .LightPart = EdgeVisibilityPart::Panel,
        },
        {
            .Name = "point behind the mesh light",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {.25F, -5, .625F},
        },
        {
            .Name = "infinite light",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Direction = {0, -.6F, .8F},
            .IsInfinite = true,
        },
        {
            .Name = "legacy infinite light",
            .Leg = EDGE_VISIBILITY_LEG_LEGACY,
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Direction = {0, -.6F, .8F},
            .IsInfinite = true,
        },
        {
            .Name = "infinite light behind the screen",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Direction = {0, -.6F, -.8F},
            .IsInfinite = true,
        },
        {
            .Name = "error bound edited to zero",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_ERROR,
        },
        {
            .Name = "blocked point light",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {1.225F, -1.5F, -3},
        },
        {
            .Name = "blocked legacy light",
            .Leg = EDGE_VISIBILITY_LEG_LEGACY,
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {1.225F, -1.5F, -3},
        },
        {
            .Name = "blocked sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {1.55F, -2, -4},
        },
        {
            .Name = "light before the blocker",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.77F, -.8F, -1.6F},
        },
        {
            .Name = "covered mask",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {-1.025F, -1.5F, -3},
        },
        {
            .Name = "covered mask, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {-1.45F, -2, -4},
        },
        {
            .Name = "mask hole",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.25F, -2.25F, -3},
        },
        {
            .Name = "mask hole, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.25F, -3, -4},
        },
        {
            .Name = "tie of a hole and an opaque triangle",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {.025F, -.6F, -3},
        },
        {
            .Name = "tie of a hole and an opaque triangle, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Endpoint = {-.05F, -.8F, -4},
        },
        {
            .Name = "close sheet",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Point = {-.65F, 0, 0},
            .Endpoint = {-.65F, -.5F, -3.5F},
        },
        {
            .Name = "close sheet, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Point = {-.65F, 0, 0},
            .Endpoint = {-.65F, -.5F, -4},
        },
        {
            .Name = "coincident instance",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Part = EdgeVisibilityPart::Knife,
            .Begin = {-1, 6, 0},
            .End = {1, 6, 0},
            .Point = {.25F, 6, 0},
            .Endpoint = {.25F, 5, -1},
        },
        {
            .Name = "coincident instance, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Part = EdgeVisibilityPart::Knife,
            .Begin = {-1, 6, 0},
            .End = {1, 6, 0},
            .Point = {.25F, 6, 0},
            .Endpoint = {.25F, -1, -4},
        },
        {
            .Name = "crossing surface",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Part = EdgeVisibilityPart::Touched,
            .Begin = {-1, 8, 0},
            .End = {1, 8, 0},
            .Point = {EdgeVisibilityScene::TOUCH_X, 8, 0},
            .Endpoint = {.4F, 7, -3},
        },
        {
            .Name = "away from the crossing surface",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Part = EdgeVisibilityPart::Touched,
            .Begin = {-1, 8, 0},
            .End = {1, 8, 0},
            .Point = {-.5F, 8, 0},
            .Endpoint = {-.5F, 7, -3},
        },
        {
            .Name = "blocked by the crossing surface",
            .Expected = EDGE_VISIBILITY_BLOCKED,
            .Part = EdgeVisibilityPart::Touched,
            .Begin = {-1, 8, 0},
            .End = {1, 8, 0},
            .Point = {-.5F, 8, 0},
            .Endpoint = {1.3F, 8, -.5F},
        },
        {
            .Name = "T-junction",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Part = EdgeVisibilityPart::Split,
            .Begin = {-1, 10, 0},
            .End = {1, 10, 0},
            .Point = {.25F, 10, 0},
            .Endpoint = {.25F, 9, -3},
        },
        {
            .Name = "T-junction from the short edge",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Part = EdgeVisibilityPart::Split,
            .Primitive = 1,
            .Begin = {0, 10, 0},
            .End = {-1, 10, 0},
            .Point = {-.5F, 10, 0},
            .Endpoint = {-.5F, 9, -3},
        },
        {
            .Name = "certified grazing",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.25F, 2, -.002F},
            .IsOriginOnly = true,
        },
        {
            .Name = "unresolved grazing",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Endpoint = {.25F, 2, -2e-6F},
            .IsOriginOnly = true,
        },
        {
            .Name = "coplanar into a face",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Endpoint = {.25F, 2, 0},
        },
        {
            .Name = "coplanar away from a face",
            .Expected = EDGE_VISIBILITY_CLEAR,
            .Endpoint = {.25F, -2, 0},
        },
        {
            .Name = "along the edge",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Endpoint = {.75F, 0, 0},
        },
        {
            .Name = "infinite light along the edge",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Direction = {1, 0, 0},
            .IsInfinite = true,
        },
        {
            .Name = "collapsed leg",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Endpoint = {.25F, -1e-6F, 0},
        },
        {
            .Name = "coincident endpoint",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Endpoint = {.25F, 0, 0},
        },
        {
            .Name = "near a vertex, grazing",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Point = {.999F, 0, 0},
            .Endpoint = {.999F, 2, -.002F},
            .IsOriginOnly = true,
        },
        {
            .Name = "non-unit infinite direction",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_RAY),
            .Direction = {0, -2, 0},
            .IsInfinite = true,
        },
        {
            .Name = "cleared",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_ARGUMENT),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_CLEARED,
        },
        {
            .Name = "stale generation",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_GENERATION,
        },
        {
            .Name = "forged instance",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_INSTANCE,
        },
        {
            .Name = "forged face",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_OTHER_FACE,
        },
        {
            .Name = "dropped face",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_DROPPED_FACE,
        },
        {
            .Name = "swapped faces",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_SWAPPED_FACES,
        },
        {
            .Name = "forged corner",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_CORNER,
        },
        {
            .Name = "point moved off the edge",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -3},
            .Edit = EDGE_VISIBILITY_EDIT_POINT,
            .EditDistance = .01F,
        },
        {
            .Name = "stale generation, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -4},
            .Edit = EDGE_VISIBILITY_EDIT_GENERATION,
        },
        {
            .Name = "dropped face, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_HIT_RECORD),
            .Endpoint = {.5F, -1.5F, -4},
            .Edit = EDGE_VISIBILITY_EDIT_DROPPED_FACE,
        },
        {
            .Name = "cleared, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_ARGUMENT),
            .Endpoint = {.5F, -1.5F, -4},
            .Edit = EDGE_VISIBILITY_EDIT_CLEARED,
        },
        {
            .Name = "light triangle out of range",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_ARGUMENT),
            .Endpoint = {.25F, -4, .5F},
            .LightPart = EdgeVisibilityPart::Panel,
            .HasBadTriangle = true,
        },
        {
            .Name = "receiver out of range",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_INVALID_ARGUMENT),
            .Endpoint = {.5F, -1.5F, -4},
            .HasBadTriangle = true,
        },
        {
            .Name = "no light sample",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_LIGHT_SAMPLE),
            .Endpoint = {.5F, -1.5F, -3},
            .HasSample = false,
        },
        {
            .Name = "no legacy light sample",
            .Leg = EDGE_VISIBILITY_LEG_LEGACY,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_LIGHT_SAMPLE),
            .Endpoint = {.5F, -1.5F, -3},
            .HasSample = false,
        },
        {
            .Name = "budget spent",
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET),
            .Endpoint = {.5F, -1.5F, -3},
            .State = EDGE_VISIBILITY_STATE_SPENT,
        },
        {
            .Name = "budget spent, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET),
            .Endpoint = {.5F, -1.5F, -4},
            .State = EDGE_VISIBILITY_STATE_SPENT,
        },
        {
            .Name = "failed before",
            .Expected = MakeEdgeVisibilityRejection(EDGE_VISIBILITY_AUTHORED_REASON),
            .Endpoint = {.5F, -1.5F, -3},
            .State = EDGE_VISIBILITY_STATE_FAILED,
        },
        {
            .Name = "failed before, cleared, sensor",
            .Leg = EDGE_VISIBILITY_LEG_SENSOR,
            .Expected = MakeEdgeVisibilityRejection(EDGE_VISIBILITY_AUTHORED_REASON),
            .Endpoint = {.5F, -1.5F, -4},
            .Edit = EDGE_VISIBILITY_EDIT_CLEARED,
            .State = EDGE_VISIBILITY_STATE_FAILED,
        },
    }};
}
/// Where the cases run: at the origin, smaller, larger, and one kilometre away, where binary32 rounds to 0.06 mm.
inline constexpr foundation::usize EDGE_VISIBILITY_PLACEMENTS = 4;
inline constexpr foundation::StaticArray<EdgeVisibilityPlacement, EDGE_VISIBILITY_PLACEMENTS>
    EDGE_VISIBILITY_PLACEMENT_TABLE{{{1, {}}, {.01F, {}}, {100, {}}, {1, {1000, -500, 250}}}};
} // namespace ludus::graphics::renderer::testing
