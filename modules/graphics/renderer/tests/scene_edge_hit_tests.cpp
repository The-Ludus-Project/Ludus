// Checked edge construction (scene_edge_hit.h, issue 3941): the CPU twin of MakeEdgeHit on the fixture scene of
// edge_hit_cases.h against an independent scan of every triangle, its placement bound across scales, malformed scene
// data that only the CPU can forge, and diffraction points from the CPU UTD solver. render_graph_edge_hit_tests.cpp
// compares the shader's records with this twin.

#include "../src/internal/reference_data.h"
#include "../src/internal/scene_edge_hit.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "edge_hit_cases.h"
#include "edge_hit_scene.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <limits>

using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
namespace testing = ludus::graphics::renderer::testing;
using internal::EdgeHit;
using internal::EdgeHitSearchCost;
using internal::EdgeHitStatus;

namespace
{
constexpr internal::EdgeHitGeneration GENERATION{{5, 3}};
// The shader's per-component error factor gamma(16) for binary32.
constexpr float64 ERROR_ROUNDINGS = LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS;
constexpr float64 UNIT_ROUNDOFF = LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF;
constexpr float64 ERROR_FACTOR = ERROR_ROUNDINGS * UNIT_ROUNDOFF / (1 - ERROR_ROUNDINGS * UNIT_ROUNDOFF);

bool AreBitsEqual(math::Vector3 first, math::Vector3 second)
{
    return std::bit_cast<uint32>(first.X) == std::bit_cast<uint32>(second.X) &&
           std::bit_cast<uint32>(first.Y) == std::bit_cast<uint32>(second.Y) &&
           std::bit_cast<uint32>(first.Z) == std::bit_cast<uint32>(second.Z);
}
bool IsCleared(const EdgeHit& edgeHit)
{
    const EdgeHit empty{};
    return edgeHit.IsValid == false && edgeHit.FaceCount == 0 && AreBitsEqual(edgeHit.PositionWorld, {}) == true &&
           edgeHit.PositionErrorWorld.X == 0 && edgeHit.PositionErrorWorld.Y == 0 &&
           edgeHit.PositionErrorWorld.Z == 0 && edgeHit.Generation[0] == 0 && edgeHit.Generation[1] == 0 &&
           edgeHit.InstanceIndex == 0 && edgeHit.SeedTriangleIndex == 0 && edgeHit.BeginCorner == 0 &&
           edgeHit.EndCorner == 0 && edgeHit.TriangleIndices[0] == empty.TriangleIndices[0] &&
           edgeHit.TriangleIndices[1] == empty.TriangleIndices[1];
}

// Every triangle of the seed's instance with both edge corners, by a full scan instead of the hierarchy.
internal::EdgeHitFaces
ScanOwners(const internal::ReferenceSceneData& scene, const internal::EdgeHitRequest& request, uint32& outCount)
{
    internal::EdgeHitFaces faces{{internal::EDGE_HIT_NO_TRIANGLE, internal::EDGE_HIT_NO_TRIANGLE}};
    outCount = 0;
    const internal::ReferenceTriangle& seed = scene.Triangles[request.TriangleIndex];
    const math::Vector3 beginWorld = seed.Positions[request.BeginCorner];
    const math::Vector3 endWorld = seed.Positions[request.EndCorner];
    for (usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        const internal::ReferenceTriangle& triangle = scene.Triangles[index];
        if (triangle.ShaderInstance != seed.ShaderInstance ||
            internal::FindWaveTriangleCorner(triangle, beginWorld) == internal::WAVE_NO_TRIANGLE_CORNER ||
            internal::FindWaveTriangleCorner(triangle, endWorld) == internal::WAVE_NO_TRIANGLE_CORNER)
        {
            continue;
        }
        if (outCount < internal::EDGE_HIT_MAX_FACES)
        {
            faces[outCount] = static_cast<uint32>(index);
        }
        ++outCount;
    }
    return faces;
}

struct CaseResult final
{
    EdgeHitStatus Status = EdgeHitStatus::Invalid;
    EdgeHit Hit{};
    EdgeHitSearchCost Cost{};
};
CaseResult Run(const internal::ReferenceSceneData& scene, const internal::EdgeHitRequest& request)
{
    CaseResult result;
    result.Status = internal::MakeEdgeHit(scene, request, result.Hit, result.Cost);
    return result;
}
} // namespace

TEST_CASE("Checked edge construction classifies every fixture case on the CPU twin", "[renderer][wave][edge-hit]")
{
    const testing::EdgeHitScene source;
    const core::UniquePtr<internal::ReferenceJob> job = testing::BuildEdgeHitReferenceScene(source);
    const internal::ReferenceSceneData& scene = job->Scene;
    // The capacity case needs an interior root, and every case a real hierarchy.
    REQUIRE(scene.Nodes.GetSize() > 1);
    REQUIRE(scene.Nodes[0].Count == 0);

    StaticArray<CaseResult, EDGE_HIT_CASE_COUNT> results{};
    for (uint32 index = 0; index < EDGE_HIT_CASE_COUNT; ++index)
    {
        CAPTURE(index);
        const testing::EdgeHitCase testCase = testing::MakeEdgeHitCase(scene, GENERATION, index);
        if (index != EDGE_HIT_CASE_BAD_TRIANGLE)
        {
            REQUIRE(testCase.Request.TriangleIndex < scene.Triangles.GetSize());
        }
        const CaseResult result = Run(scene, testCase.Request);
        results[index] = result;
        CHECK(result.Status == testCase.Expected);
        // The hierarchy walk is bounded in time and memory on every outcome.
        CHECK(result.Cost.NodeVisits <= scene.Nodes.GetSize());
        CHECK(result.Cost.StackPeak <= testCase.Request.StackCapacity);
        if (result.Status != EdgeHitStatus::Ready)
        {
            CHECK(IsCleared(result.Hit) == true);
            continue;
        }
        const EdgeHit& hit = result.Hit;
        CHECK(hit.IsValid == true);
        CHECK(hit.FaceCount == testCase.ExpectedFaces);
        CHECK(AreBitsEqual(hit.PositionWorld, testCase.Request.PointWorld) == true);
        CHECK(hit.Generation[0] == GENERATION[0]);
        CHECK(hit.Generation[1] == GENERATION[1]);
        CHECK(hit.SeedTriangleIndex == testCase.Request.TriangleIndex);
        CHECK(hit.BeginCorner == testCase.Request.BeginCorner);
        CHECK(hit.EndCorner == testCase.Request.EndCorner);
        CHECK(hit.InstanceIndex == scene.Triangles[hit.SeedTriangleIndex].ShaderInstance);
        // The bound is the shader's, positive along the edge and finite.
        const math::Vector3 beginWorld = scene.Triangles[hit.SeedTriangleIndex].Positions[hit.BeginCorner];
        const math::Vector3 endWorld = scene.Triangles[hit.SeedTriangleIndex].Positions[hit.EndCorner];
        const float64 expectedErrorX =
            (math::Abs(static_cast<float64>(beginWorld.X)) + math::Abs(static_cast<float64>(endWorld.X)) +
             math::Abs(static_cast<float64>(hit.PositionWorld.X))) *
            ERROR_FACTOR;
        CHECK(hit.PositionErrorWorld.X == expectedErrorX);
        CHECK(hit.PositionErrorWorld.X > 0);
        // Faces: ascending, the seed among them, and exactly the owners a full scan finds.
        uint32 ownerCount = 0;
        const internal::EdgeHitFaces owners = ScanOwners(scene, testCase.Request, ownerCount);
        REQUIRE(ownerCount == hit.FaceCount);
        if (hit.FaceCount == 1)
        {
            CHECK(hit.TriangleIndices[0] == owners[0]);
            CHECK(hit.TriangleIndices[1] == internal::EDGE_HIT_NO_TRIANGLE);
        }
        else
        {
            CHECK(hit.TriangleIndices[0] == math::Min(owners[0], owners[1]));
            CHECK(hit.TriangleIndices[1] == math::Max(owners[0], owners[1]));
        }
        CHECK((hit.TriangleIndices[0] == hit.SeedTriangleIndex || hit.TriangleIndices[1] == hit.SeedTriangleIndex) ==
              true);
        // The result is current in its generation and in no other, and a forged instance is not.
        CHECK(internal::IsEdgeHitCurrent(scene, GENERATION, hit) == true);
        internal::EdgeHitGeneration stale = GENERATION;
        stale[0] ^= 1U;
        CHECK(internal::IsEdgeHitCurrent(scene, stale, hit) == false);
        EdgeHit forged = hit;
        forged.InstanceIndex += 1;
        CHECK(internal::IsEdgeHitCurrent(scene, GENERATION, forged) == false);
    }

    const EdgeHit& interior = results[EDGE_HIT_CASE_INTERIOR].Hit;
    // Reversed corners and the other seed name the same faces.
    for (const uint32 index : {static_cast<uint32>(EDGE_HIT_CASE_REVERSED),
                               static_cast<uint32>(EDGE_HIT_CASE_OTHER_SEED),
                               static_cast<uint32>(EDGE_HIT_CASE_DEFAULT_STACK)})
    {
        CAPTURE(index);
        CHECK(results[index].Hit.TriangleIndices[0] == interior.TriangleIndices[0]);
        CHECK(results[index].Hit.TriangleIndices[1] == interior.TriangleIndices[1]);
        CHECK(results[index].Hit.InstanceIndex == interior.InstanceIndex);
    }
    // The coincident instance resolves to its own faces only.
    const EdgeHit& coincident = results[EDGE_HIT_CASE_COINCIDENT].Hit;
    CHECK(coincident.InstanceIndex != interior.InstanceIndex);
    for (uint32 face = 0; face < internal::EDGE_HIT_MAX_FACES; ++face)
    {
        CHECK(coincident.TriangleIndices[face] != interior.TriangleIndices[0]);
        CHECK(coincident.TriangleIndices[face] != interior.TriangleIndices[1]);
    }
    // Swapping a face for one of another edge fails IsEdgeHitCurrent.
    EdgeHit knife = results[EDGE_HIT_CASE_KNIFE].Hit;
    const uint32 otherFace = interior.TriangleIndices[0] == knife.SeedTriangleIndex ? interior.TriangleIndices[1]
                                                                                    : interior.TriangleIndices[0];
    knife.TriangleIndices = {
        {math::Min(knife.SeedTriangleIndex, otherFace), math::Max(knife.SeedTriangleIndex, otherFace)}};
    knife.FaceCount = 2;
    CHECK(internal::IsEdgeHitCurrent(scene, GENERATION, knife) == false);
    // The bound grows with the coordinates: an offset the unit wedge rejects lies within the far wedge's bound.
    CHECK(results[EDGE_HIT_CASE_FAR].Hit.PositionErrorWorld.X > interior.PositionErrorWorld.X);
    CHECK(results[EDGE_HIT_CASE_NEAR_OFF_LINE].Status == EdgeHitStatus::Invalid);
    CHECK(results[EDGE_HIT_CASE_FAR_NEAR_LINE].Status == EdgeHitStatus::Ready);
    // The capacity case stops at the root's children.
    CHECK(results[EDGE_HIT_CASE_CAPACITY].Cost.NodeVisits == 1);
}

TEST_CASE("Checked edge placement bounds rounding at every scale", "[renderer][wave][edge-hit]")
{
    constexpr StaticArray<float32, 3> SCALES{{1e-3F, 1, 1e3F}};
    constexpr float32 TRANSLATION_EDGES = 10;
    constexpr float32 INTERIOR_FRACTION = .3F;
    constexpr float64 INSIDE_BOUND = .25;
    constexpr float64 OUTSIDE_BOUND = 4;
    for (const float32 scale : SCALES)
    {
        CAPTURE(scale);
        const float32 beginX = TRANSLATION_EDGES * scale;
        const math::Vector3 beginWorld = {beginX, 0, 0};
        const math::Vector3 endWorld = {(TRANSLATION_EDGES + 1) * scale, 0, 0};
        const math::Vector3 pointWorld = {(TRANSLATION_EDGES + INTERIOR_FRACTION) * scale, 0, 0};
        math::Vector3d errorWorld{};
        REQUIRE(internal::CheckEdgeHitPlacement(beginWorld, endWorld, pointWorld, errorWorld) == EdgeHitStatus::Ready);
        const float64 bound = errorWorld.X;
        CHECK(bound > 0);
        CHECK(errorWorld.Y == 0);
        CHECK(errorWorld.Z == 0);
        // Across the edge: inside the bound is on the line, outside it is not.
        const float32 inside = static_cast<float32>(bound * INSIDE_BOUND);
        const float32 outside = static_cast<float32>(bound * OUTSIDE_BOUND);
        math::Vector3d unused{};
        CHECK(internal::CheckEdgeHitPlacement(beginWorld, endWorld, {pointWorld.X, inside, 0}, unused) ==
              EdgeHitStatus::Ready);
        CHECK(internal::CheckEdgeHitPlacement(beginWorld, endWorld, {pointWorld.X, outside, 0}, unused) ==
              EdgeHitStatus::Invalid);
        // Along the edge: a point within the bound of an end is corner diffraction, beyond it past the end invalid.
        CHECK(internal::CheckEdgeHitPlacement(beginWorld, endWorld, beginWorld, unused) == EdgeHitStatus::Unsupported);
        CHECK(internal::CheckEdgeHitPlacement(beginWorld, endWorld, endWorld, unused) == EdgeHitStatus::Unsupported);
        const math::Vector3 pastEnd = {(TRANSLATION_EDGES + 1 + INTERIOR_FRACTION) * scale, 0, 0};
        CHECK(internal::CheckEdgeHitPlacement(beginWorld, endWorld, pastEnd, unused) == EdgeHitStatus::Invalid);
        const math::Vector3 beforeBegin = {(TRANSLATION_EDGES - INTERIOR_FRACTION) * scale, 0, 0};
        CHECK(internal::CheckEdgeHitPlacement(beginWorld, endWorld, beforeBegin, unused) == EdgeHitStatus::Invalid);
    }
    // Failures preserve the output: a zero-length edge and a non-finite point.
    const math::Vector3d sentinel{1, 2, 3};
    math::Vector3d preserved = sentinel;
    CHECK(internal::CheckEdgeHitPlacement({1, 0, 0}, {1, 0, 0}, {1, 0, 0}, preserved) == EdgeHitStatus::Invalid);
    CHECK(internal::CheckEdgeHitPlacement({0, 0, 0},
                                          {1, 0, 0},
                                          {std::numeric_limits<float32>::quiet_NaN(), 0, 0},
                                          preserved) == EdgeHitStatus::Invalid);
    CHECK(preserved.X == sentinel.X);
    CHECK(preserved.Y == sentinel.Y);
    CHECK(preserved.Z == sentinel.Z);
}

TEST_CASE("Checked edge construction rejects malformed scene data", "[renderer][wave][edge-hit]")
{
    const testing::EdgeHitScene source;
    core::UniquePtr<internal::ReferenceJob> job = testing::BuildEdgeHitReferenceScene(source);
    internal::ReferenceSceneData& scene = job->Scene;
    const testing::EdgeHitCase interior = testing::MakeEdgeHitCase(scene, GENERATION, EDGE_HIT_CASE_INTERIOR);
    REQUIRE(Run(scene, interior.Request).Status == EdgeHitStatus::Ready);
    const EdgeHit reference = Run(scene, interior.Request).Hit;
    REQUIRE(scene.Nodes[0].Count == 0);

    // A cycle: the root's child is the root again. The walk stops after one visit per node.
    {
        const internal::ReferenceBvhNode saved = scene.Nodes[0];
        scene.Nodes[0].Right = 0;
        scene.Nodes[0].Left = 0;
        const CaseResult result = Run(scene, interior.Request);
        CHECK(result.Status == EdgeHitStatus::Invalid);
        CHECK(result.Cost.NodeVisits == scene.Nodes.GetSize());
        CHECK(IsCleared(result.Hit) == true);
        scene.Nodes[0] = saved;
    }
    // A child index outside the hierarchy.
    {
        const internal::ReferenceBvhNode saved = scene.Nodes[0];
        scene.Nodes[0].Left = static_cast<uint32>(scene.Nodes.GetSize());
        CHECK(Run(scene, interior.Request).Status == EdgeHitStatus::Invalid);
        scene.Nodes[0] = saved;
    }
    // A primitive order entry outside the triangle table.
    {
        Array<uint32> saved;
        REQUIRE(saved.TryResize(scene.Order.GetSize()) == true);
        for (usize index = 0; index < scene.Order.GetSize(); ++index)
        {
            saved[index] = scene.Order[index];
            scene.Order[index] = static_cast<uint32>(scene.Triangles.GetSize());
        }
        CHECK(Run(scene, interior.Request).Status == EdgeHitStatus::Invalid);
        for (usize index = 0; index < scene.Order.GetSize(); ++index)
        {
            scene.Order[index] = saved[index];
        }
    }
    // A hierarchy whose root bounds exclude the edge never reaches the seed.
    {
        const internal::ReferenceBvhNode saved = scene.Nodes[0];
        constexpr float32 FAR_AWAY = 1e6F;
        scene.Nodes[0].Bounds = {{FAR_AWAY, FAR_AWAY, FAR_AWAY}, {FAR_AWAY, FAR_AWAY, FAR_AWAY}};
        const CaseResult result = Run(scene, interior.Request);
        CHECK(result.Status == EdgeHitStatus::Invalid);
        CHECK(result.Cost.NodeVisits == 1);
        scene.Nodes[0] = saved;
    }
    // A neighbour whose third corner lies on the edge line (zero area), and a non-finite seed corner.
    {
        const uint32 neighbour = reference.TriangleIndices[0] == reference.SeedTriangleIndex
                                     ? reference.TriangleIndices[1]
                                     : reference.TriangleIndices[0];
        internal::ReferenceTriangle& triangle = scene.Triangles[neighbour];
        const math::Vector3 beginWorld = scene.Triangles[reference.SeedTriangleIndex].Positions[reference.BeginCorner];
        const math::Vector3 endWorld = scene.Triangles[reference.SeedTriangleIndex].Positions[reference.EndCorner];
        const uint32 opposite = internal::WAVE_TRIANGLE_CORNERS * (internal::WAVE_TRIANGLE_CORNERS - 1) / 2 -
                                internal::FindWaveTriangleCorner(triangle, beginWorld) -
                                internal::FindWaveTriangleCorner(triangle, endWorld);
        const math::Vector3 saved = triangle.Positions[opposite];
        triangle.Positions[opposite] = (beginWorld + endWorld) * .5F;
        CHECK(Run(scene, interior.Request).Status == EdgeHitStatus::Invalid);
        triangle.Positions[opposite] = saved;
        internal::ReferenceTriangle& seed = scene.Triangles[reference.SeedTriangleIndex];
        const uint32 seedOpposite = internal::WAVE_TRIANGLE_CORNERS * (internal::WAVE_TRIANGLE_CORNERS - 1) / 2 -
                                    reference.BeginCorner - reference.EndCorner;
        const math::Vector3 savedSeed = seed.Positions[seedOpposite];
        seed.Positions[seedOpposite].Z = std::numeric_limits<float32>::infinity();
        CHECK(Run(scene, interior.Request).Status == EdgeHitStatus::Invalid);
        seed.Positions[seedOpposite] = savedSeed;
    }
    REQUIRE(Run(scene, interior.Request).Status == EdgeHitStatus::Ready);
    // Requests outside the stack range are invalid; a scene without a hierarchy is outside this profile.
    internal::EdgeHitRequest request = interior.Request;
    request.StackCapacity = internal::EDGE_HIT_STACK_CAPACITY + 1;
    CHECK(Run(scene, request).Status == EdgeHitStatus::Invalid);
    REQUIRE(scene.Nodes.TryResize(0) == true);
    CHECK(Run(scene, interior.Request).Status == EdgeHitStatus::Unsupported);
}

TEST_CASE("Checked edge construction accepts the CPU UTD solver's diffraction points", "[renderer][wave][edge-hit]")
{
    const testing::EdgeHitScene source;
    const core::UniquePtr<internal::ReferenceJob> job = testing::BuildEdgeHitReferenceScene(source);
    const internal::ReferenceSceneData& scene = job->Scene;
    const testing::EdgeHitCase interior = testing::MakeEdgeHitCase(scene, GENERATION, EDGE_HIT_CASE_INTERIOR);
    const internal::ReferenceTriangle& seed = scene.Triangles[interior.Request.TriangleIndex];
    const auto widen = [](math::Vector3 value) {
        return math::Vector3d{static_cast<float64>(value.X),
                              static_cast<float64>(value.Y),
                              static_cast<float64>(value.Z)};
    };
    const math::Vector3d beginWorld = widen(seed.Positions[interior.Request.BeginCorner]);
    const math::Vector3d endWorld = widen(seed.Positions[interior.Request.EndCorner]);
    internal::UtdEdge edge;
    REQUIRE(internal::TryMakeUtdEdge(beginWorld,
                                     endWorld,
                                     {0, EDGE_HIT_OPPOSITE_DISTANCE, 0},
                                     {0, 0, EDGE_HIT_OPPOSITE_DISTANCE},
                                     2,
                                     edge) == true);
    // Sources below the wedge's lower face and receivers behind its back face, sweeping the point along the edge.
    constexpr int32 STEPS = 9;
    constexpr float64 SWEEP_HALF_WIDTH = 1.5;
    constexpr float64 END_CLEARANCE = 1e-3;
    uint32 diffracting = 0;
    for (int32 sourceStep = 0; sourceStep < STEPS; ++sourceStep)
    {
        for (int32 receiverStep = 0; receiverStep < STEPS; ++receiverStep)
        {
            const float64 sourceX = SWEEP_HALF_WIDTH * (2.0 * static_cast<float64>(sourceStep) / (STEPS - 1) - 1);
            const float64 receiverX = SWEEP_HALF_WIDTH * (2.0 * static_cast<float64>(receiverStep) / (STEPS - 1) - 1);
            const internal::UtdEdgeField field =
                internal::EvaluateUtdEdgeField(edge,
                                               {sourceX, EDGE_HIT_UTD_SOURCE_Y, EDGE_HIT_UTD_SOURCE_Z},
                                               {receiverX, EDGE_HIT_UTD_RECEIVER_Y, EDGE_HIT_UTD_RECEIVER_Z},
                                               EDGE_HIT_UTD_WAVELENGTH);
            if (field.IsDiffracting == false)
            {
                continue;
            }
            ++diffracting;
            CAPTURE(sourceX, receiverX);
            internal::EdgeHitRequest request = interior.Request;
            request.PointWorld = {static_cast<float32>(field.PointWorld.X),
                                  static_cast<float32>(field.PointWorld.Y),
                                  static_cast<float32>(field.PointWorld.Z)};
            const CaseResult result = Run(scene, request);
            // A diffraction point is never off the edge; near a vertex it is corner diffraction.
            const float64 clearance = math::Min(field.PointWorld.X - beginWorld.X, endWorld.X - field.PointWorld.X);
            CHECK(result.Status == (clearance > END_CLEARANCE ? EdgeHitStatus::Ready : EdgeHitStatus::Unsupported));
        }
    }
    CHECK(diffracting > 0);
}
