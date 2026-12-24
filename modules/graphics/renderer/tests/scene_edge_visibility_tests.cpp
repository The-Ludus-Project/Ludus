// Edge visibility (scene_edge_visibility.h, issue 3942): the CPU twin's segments, classified by an independent scan of
// every triangle, against the authored answer of each fixture case at several scales and far from the origin, the
// contact bound against a dense sampling of the face, and hierarchy failures that only the CPU can forge.
// render_graph_edge_visibility_tests.cpp compares the shader's records with the same answers.

#include "../src/internal/reference_data.h"
#include "../src/internal/scene_edge_hit.h"
#include "../src/internal/scene_edge_visibility.h"
#include "edge_visibility_cases.luslh"
#include "edge_visibility_scene.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
namespace testing = ludus::graphics::renderer::testing;
using internal::EdgeVisibilityStatus;

namespace
{
constexpr internal::EdgeHitGeneration GENERATION{{5, 3}};
} // namespace

TEST_CASE("Edge visibility answers every fixture case on the CPU twin", "[renderer][wave][edge-visibility]")
{
    const testing::EdgeVisibilityCases cases = testing::MakeEdgeVisibilityCases();
    for (const testing::EdgeVisibilityPlacement& placement : testing::EDGE_VISIBILITY_PLACEMENT_TABLE)
    {
        const testing::EdgeVisibilityScene source{placement};
        const core::UniquePtr<internal::ReferenceJob> job = testing::BuildEdgeVisibilityReferenceScene(source);
        const internal::ReferenceSceneData& scene = job->Scene;
        for (const testing::EdgeVisibilityCase& testCase : cases)
        {
            CAPTURE(placement.Scale, placement.OffsetWorld.X, testCase.Name);
            const testing::EdgeVisibilityCaseWords words =
                testing::EncodeEdgeVisibilityCase(scene, placement, testCase);
            const testing::EdgeVisibilityResult result =
                testing::EvaluateEdgeVisibilityCase(scene,
                                                    GENERATION,
                                                    words,
                                                    testing::ComputeEdgeVisibilityReceiver(scene, words));
            if (testCase.IsOriginOnly == true && placement.OffsetWorld.X != 0)
            {
                // Far from the origin the wider bound may reject the leg, but never reports a wrong occluder.
                CHECK(result.Answer.Query != testing::EDGE_VISIBILITY_SURFACE);
                continue;
            }
            CHECK(result.Construction == internal::EdgeHitStatus::Ready);
            CHECK(result.Answer.Query == testCase.Expected.Query);
            CHECK(result.Answer.Reason == testCase.Expected.Reason);
            CHECK(result.Answer.VisibilityQueries == testCase.Expected.VisibilityQueries);
        }
    }
}

TEST_CASE("The edge contact bound covers every point of the face near the leg", "[renderer][wave][edge-visibility]")
{
    // A thin skewed face, so that its normal and in-plane direction are no coordinate axes.
    const math::Vector3 beginWorld{-1, .25F, .5F};
    const math::Vector3 endWorld{1, .5F, -.25F};
    const math::Vector3 oppositeWorld{.75F, 1, .125F};
    const internal::EdgeFaceCorners corners
    {
        .BeginWorld = beginWorld,
        .EndWorld = endWorld,
        .OppositeWorld = oppositeWorld,
    };
    const auto widen = [](math::Vector3 value) {
        return math::Vector3d{static_cast<float64>(value.X),
                              static_cast<float64>(value.Y),
                              static_cast<float64>(value.Z)};
    };
    const math::Vector3d edgeWorld = widen(endWorld) - widen(beginWorld);
    const math::Vector3d sideWorld = widen(oppositeWorld) - widen(beginWorld);
    const math::Vector3d pointWorld = widen(beginWorld) + edgeWorld * .5;
    constexpr float64 RADIUS = 1e-3;
    constexpr int32 DIRECTION_STEPS = 12;
    constexpr int32 FACE_STEPS = 64;
    uint32 boundedCount = 0;
    for (int32 azimuth = 0; azimuth < DIRECTION_STEPS; ++azimuth)
    {
        for (int32 elevation = 1; elevation < DIRECTION_STEPS; ++elevation)
        {
            const float64 phi = 2 * math::kPi * azimuth / DIRECTION_STEPS;
            const float64 theta = math::kPi * elevation / DIRECTION_STEPS;
            const math::Vector3d directionWorld{math::Sin(theta) * math::Cos(phi),
                                                math::Sin(theta) * math::Sin(phi),
                                                math::Cos(theta)};
            const float64 bound = internal::BoundEdgeFaceContact(corners, directionWorld, RADIUS);
            if (bound < 0)
            {
                continue;
            }
            ++boundedCount;
            CAPTURE(azimuth, elevation, bound);
            // The leg's line lies within RADIUS of the edge point, so it can touch only face points within RADIUS of
            // the exact ray. None of those lies past the bound.
            for (int32 first = 0; first <= FACE_STEPS; ++first)
            {
                for (int32 second = 0; second <= FACE_STEPS - first; ++second)
                {
                    const math::Vector3d faceWorld = widen(beginWorld) +
                                                     edgeWorld * (static_cast<float64>(first) / FACE_STEPS) +
                                                     sideWorld * (static_cast<float64>(second) / FACE_STEPS);
                    const math::Vector3d offsetWorld = faceWorld - pointWorld;
                    const float64 distance = math::Dot(offsetWorld, directionWorld);
                    if (distance > bound && math::Length(offsetWorld - directionWorld * distance) < RADIUS)
                    {
                        FAIL_CHECK("A face point past the bound lies within the contact radius");
                    }
                }
            }
        }
    }
    CHECK(boundedCount > 0);
    // Within the plane, only a direction away from the face is bounded; along the edge nothing is.
    const math::Vector3d unitEdge = edgeWorld * (1 / math::Length(edgeWorld));
    const math::Vector3d normal = math::Cross(edgeWorld, sideWorld);
    const math::Vector3d inward = math::Cross(normal * (1 / math::Length(normal)), unitEdge);
    CHECK(internal::BoundEdgeFaceContact(corners, inward, RADIUS) < 0);
    CHECK(internal::BoundEdgeFaceContact(corners, unitEdge, RADIUS) < 0);
    const float64 receding = internal::BoundEdgeFaceContact(corners, inward * -1.0, RADIUS);
    CHECK(receding >= RADIUS);
    CHECK(receding < RADIUS * 2);
}

TEST_CASE("Edge visibility reports hierarchy failures and preserves its output", "[renderer][wave][edge-visibility]")
{
    const testing::EdgeVisibilityPlacement placement;
    const testing::EdgeVisibilityScene source{placement};
    core::UniquePtr<internal::ReferenceJob> job = testing::BuildEdgeVisibilityReferenceScene(source);
    internal::ReferenceSceneData& scene = job->Scene;
    const uint32 seed = testing::FindEdgeVisibilityTriangle(scene, testing::EdgeVisibilityPart::Wedge, 0);
    const internal::ReferenceTriangle& triangle = scene.Triangles[seed];
    const internal::EdgeHitRequest request
    {
        .Generation = GENERATION,
        .TriangleIndex = seed,
        .BeginCorner = internal::FindWaveTriangleCorner(triangle, {-1, 0, 0}),
        .EndCorner = internal::FindWaveTriangleCorner(triangle, {1, 0, 0}),
        .PointWorld = {.25F, 0, 0},
    };
    internal::EdgeHit edgeHit;
    internal::EdgeHitSearchCost cost;
    REQUIRE(internal::MakeEdgeHit(scene, request, edgeHit, cost) == internal::EdgeHitStatus::Ready);
    const internal::EdgeVisibilityLight light
    {
        .PositionWorld = {.5F, -1.5F, -3},
        .DirectionWorld = {},
        .TriangleIndex = internal::EDGE_HIT_NO_TRIANGLE,
        .HasFiniteEndpoint = true,
    };
    const internal::EdgeVisibilityReceiver receiver
    {
        .PositionWorld = {.5F, -1.5F, -4},
        .TriangleIndex = testing::FindEdgeVisibilityTriangle(scene, testing::EdgeVisibilityPart::Screen, 0),
    };
    internal::EdgeVisibilitySegment segment;
    REQUIRE(internal::MakeEdgeLightSegment(scene, GENERATION, edgeHit, light, segment) == EdgeVisibilityStatus::Ready);
    CHECK(segment.ExcludedTriangles[0] == edgeHit.TriangleIndices[0]);
    CHECK(segment.ExcludedTriangles[1] == edgeHit.TriangleIndices[1]);
    // The light leg starts at the edge point itself, with no offset.
    CHECK(segment.OriginWorld.X == request.PointWorld.X);
    CHECK(segment.OriginWorld.Y == request.PointWorld.Y);
    CHECK(segment.OriginWorld.Z == request.PointWorld.Z);

    constexpr float64 SENTINEL = -7;
    segment.MaximumDistanceWorld = SENTINEL;
    const internal::ReferenceBvhNode savedRoot = scene.Nodes[0];
    const usize nodeCount = scene.Nodes.GetSize();
    // A left-deep chain whose every level leaves its right child on the stack, one level deeper than the stack holds.
    constexpr uint32 LEVELS = internal::EDGE_HIT_STACK_CAPACITY + 1;
    REQUIRE(scene.Nodes.TryResize(nodeCount + usize{LEVELS} * 2) == true);
    uint32 parent = 0;
    for (uint32 level = 0; level < LEVELS; ++level)
    {
        const uint32 child = static_cast<uint32>(nodeCount) + level * 2;
        scene.Nodes[parent].Bounds = savedRoot.Bounds;
        scene.Nodes[parent].Count = 0;
        scene.Nodes[parent].Left = child;
        scene.Nodes[parent].Right = child + 1;
        scene.Nodes[child] = savedRoot;
        scene.Nodes[child + 1] = savedRoot;
        parent = child;
    }
    CHECK(internal::MakeEdgeLightSegment(scene, GENERATION, edgeHit, light, segment) ==
          EdgeVisibilityStatus::Traversal);
    CHECK(internal::MakeEdgeReceiverSegment(scene, GENERATION, receiver, edgeHit, segment) ==
          EdgeVisibilityStatus::Traversal);
    REQUIRE(scene.Nodes.TryResize(nodeCount) == true);
    // A hierarchy that no longer reaches the edge cannot confirm its faces.
    constexpr float32 FAR_AWAY = 1e6F;
    scene.Nodes[0] = savedRoot;
    scene.Nodes[0].Bounds = {{FAR_AWAY, FAR_AWAY, FAR_AWAY}, {FAR_AWAY, FAR_AWAY, FAR_AWAY}};
    CHECK(internal::MakeEdgeLightSegment(scene, GENERATION, edgeHit, light, segment) ==
          EdgeVisibilityStatus::HitRecord);
    CHECK(segment.MaximumDistanceWorld == SENTINEL);
    scene.Nodes[0] = savedRoot;
    CHECK(internal::MakeEdgeReceiverSegment(scene, GENERATION, receiver, edgeHit, segment) ==
          EdgeVisibilityStatus::Ready);
    CHECK(segment.MaximumDistanceWorld > 0);
}
