// Small analytic casts shared by native tests and the installed collision probe.
#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>
#include <ludus/physics/collision/triangle_mesh.h>

namespace ludus::physics::collision::test::boundary
{
namespace math = foundation::math;
using foundation::StaticArray;
using math::Vector3;
using math::Vector3d;

inline constexpr float64 AMBIGUITY_METERS = 1.0e-6;
inline constexpr usize TRIANGLE_CORNER_COUNT = 3;
inline constexpr StaticArray<Vector3, TRIANGLE_CORNER_COUNT> TRIANGLE_MESH{
    Vector3{-2, 0, -1},
    Vector3{0, 0, 2},
    Vector3{2, 0, -1},
};
inline constexpr float64 TRIANGLE_EXTENT_METERS = 2.0;
inline constexpr float64 EDGE_Z_METERS = -1.0;
inline constexpr float64 SPHERE_RADIUS_METERS = 0.5;
inline constexpr float64 FACE_START_METERS = 1.5;
inline constexpr float64 GRAZE_TRAVEL_METERS = 3.0;
inline constexpr float64 OUTSIDE_BAND_METERS = 1.0 / 524288.0;
inline constexpr float64 INSIDE_BAND_METERS = 1.0 / 4194304.0;
inline constexpr Vector3d OFFSET_MESH{0.5, -0.5, 0.25};
inline constexpr Vector3d FACE_NORMAL_MESH{0, 1, 0};
inline constexpr StaticArray<QueryTraversal, 2> TRAVERSALS{QueryTraversal::Hierarchy, QueryTraversal::AllTriangles};

// Thanks to Xuanyi Lin, Michelle Simon and Nan Niu, "Scientific Software Testing Goes Serverless:
// Creating and Invoking Metamorphic Functions", IEEE Software 38(1), Function Creation,
// https://doi.org/10.1109/MS.2020.3029468. Apply the same proper rotation to both inputs and check the paired results.
inline Vector3d RotateQuarterTurn(Vector3d vectorMesh) noexcept
{
    return {vectorMesh.X, -vectorMesh.Z, vectorMesh.Y};
}

inline Vector3d WidenFixtureVertex(Vector3 vertex) noexcept
{
    return {static_cast<float64>(vertex.X), static_cast<float64>(vertex.Y), static_cast<float64>(vertex.Z)};
}

inline bool TryCookTriangle(bool shouldTransform, TriangleMesh& outMesh) noexcept
{
    constexpr StaticArray<uint32, TRIANGLE_CORNER_COUNT> INDICES{0, 1, 2};
    StaticArray<Vector3, TRIANGLE_CORNER_COUNT> corners = TRIANGLE_MESH;
    if (shouldTransform == true)
    {
        for (Vector3& cornerMesh : corners)
        {
            const Vector3d transformedMesh = RotateQuarterTurn(WidenFixtureVertex(cornerMesh)) + OFFSET_MESH;
            cornerMesh = {static_cast<float32>(transformedMesh.X),
                          static_cast<float32>(transformedMesh.Y),
                          static_cast<float32>(transformedMesh.Z)};
        }
    }
    return TriangleMesh::TryCook(
               {
                   .PositionsMesh = corners,
                   .Indices = INDICES,
               },
               {},
               outMesh)
               .Result == Status::Success;
}

struct ExpectedContact final
{
    bool HasHit = false;
    bool HasStartedOverlapping = false;
    float64 EarliestDistanceMeters = 0.0;
    float64 LatestDistanceMeters = 0.0;
};

struct SphereCase final
{
    const char* Name;
    Vector3d StartMesh;
    float64 TravelMeters;
    ExpectedContact Expected;
    bool ShouldCheckFaceGeometry = false;
    bool ShouldTransform = false;
    bool ShouldRunInSdk = true;
};

inline float64 GetSphereContactTolerance(Vector3d startMesh, float64 travelMeters) noexcept
{
    // All starts have x = 0 and 0 <= y <= 2. Bounds in z are [-1, 2]; the offset cancels in relative coordinates.
    const float64 farthestBoundMeters = TRIANGLE_EXTENT_METERS + math::Max(0.0, -startMesh.Z);
    return (farthestBoundMeters + travelMeters + SPHERE_RADIUS_METERS) * CONVEX_CAST_RELATIVE_TOLERANCE;
}

inline ExpectedContact MakeGrazingExpectation(float64 lateralDistanceMeters) noexcept
{
    constexpr float64 RADIUS_SQUARED = SPHERE_RADIUS_METERS * SPHERE_RADIUS_METERS;
    const Vector3d startMesh{0, FACE_START_METERS, EDGE_Z_METERS - lateralDistanceMeters};
    const float64 tolerance = GetSphereContactTolerance(startMesh, GRAZE_TRAVEL_METERS);
    const float64 expandedRadius = SPHERE_RADIUS_METERS + tolerance;
    // Along this line the nearest triangle point is (0, 0, -1). The spherical section
    // at that edge gives the contact interval from the tolerated to the exact radius.
    const float64 lateralSquared = lateralDistanceMeters * lateralDistanceMeters;
    if (lateralDistanceMeters > expandedRadius)
    {
        return {};
    }
    return {true,
            false,
            FACE_START_METERS - math::Sqrt(expandedRadius * expandedRadius - lateralSquared) - tolerance,
            FACE_START_METERS - math::Sqrt(math::Max(0.0, RADIUS_SQUARED - lateralSquared)) + tolerance};
}

inline constexpr usize SPHERE_CASE_COUNT = 8;

inline StaticArray<SphereCase, SPHERE_CASE_COUNT> MakeSphereCases() noexcept
{
    constexpr float64 FACE_DISTANCE_METERS = FACE_START_METERS - SPHERE_RADIUS_METERS;
    constexpr float64 SCALE_WITHOUT_TRAVEL = TRIANGLE_EXTENT_METERS + SPHERE_RADIUS_METERS;
    constexpr float64 RELATIVE_TOLERANCE = CONVEX_CAST_RELATIVE_TOLERANCE;
    // Solve start height - travel - radius = k * (scale without travel + travel).
    // The first admissible contact at the end is excluded by the half-open sweep.
    constexpr float64 ENDPOINT_TRAVEL_METERS =
        (FACE_DISTANCE_METERS - RELATIVE_TOLERANCE * SCALE_WITHOUT_TRAVEL) / (1.0 + RELATIVE_TOLERANCE);
    constexpr float64 INTERIOR_TRAVEL_METERS = FACE_DISTANCE_METERS + 2.0 * OUTSIDE_BAND_METERS;
    const Vector3d startMesh{0, FACE_START_METERS, 0};
    const float64 tolerance = GetSphereContactTolerance(startMesh, INTERIOR_TRAVEL_METERS);
    const float64 outsideHitMeters = SPHERE_RADIUS_METERS - OUTSIDE_BAND_METERS;
    const float64 outsideMissMeters = SPHERE_RADIUS_METERS + OUTSIDE_BAND_METERS;
    const float64 insideHitMeters = SPHERE_RADIUS_METERS - INSIDE_BAND_METERS;
    const float64 insideMissMeters = SPHERE_RADIUS_METERS + INSIDE_BAND_METERS;
    return StaticArray<SphereCase, SPHERE_CASE_COUNT>{
        SphereCase{"touching start", {0, SPHERE_RADIUS_METERS, 0}, 1.0, {true, false, 0, 0}, true},
        SphereCase{"overlapping start", {0, SPHERE_RADIUS_METERS * 0.5, 0}, 1.0, {true, true, 0, 0}},
        SphereCase{"end-of-sweep miss", startMesh, ENDPOINT_TRAVEL_METERS, {}, false, true},
        SphereCase{"nearby interior face hit",
                   startMesh,
                   INTERIOR_TRAVEL_METERS,
                   {true, false, FACE_DISTANCE_METERS - tolerance, FACE_DISTANCE_METERS + tolerance},
                   true,
                   true},
        SphereCase{"graze inside band, hit",
                   {0, FACE_START_METERS, EDGE_Z_METERS - insideHitMeters},
                   GRAZE_TRAVEL_METERS,
                   MakeGrazingExpectation(insideHitMeters)},
        SphereCase{"graze inside band, miss",
                   {0, FACE_START_METERS, EDGE_Z_METERS - insideMissMeters},
                   GRAZE_TRAVEL_METERS,
                   MakeGrazingExpectation(insideMissMeters),
                   false,
                   false,
                   false},
        SphereCase{"graze outside band, hit",
                   {0, FACE_START_METERS, EDGE_Z_METERS - outsideHitMeters},
                   GRAZE_TRAVEL_METERS,
                   MakeGrazingExpectation(outsideHitMeters),
                   false,
                   false,
                   false},
        SphereCase{"graze outside band, miss",
                   {0, FACE_START_METERS, EDGE_Z_METERS - outsideMissMeters},
                   GRAZE_TRAVEL_METERS,
                   MakeGrazingExpectation(outsideMissMeters)},
    };
}

inline ConvexCastInput MakeSphereInput(const SphereCase& fixture, bool shouldTransform) noexcept
{
    const Vector3d translationMesh{0, -fixture.TravelMeters, 0};
    return
    {
        .Shape = MakeSphereShape(SPHERE_RADIUS_METERS),
        .PositionMesh =
            shouldTransform == true ? RotateQuarterTurn(fixture.StartMesh) + OFFSET_MESH : fixture.StartMesh,
        .TranslationMesh = shouldTransform == true ? RotateQuarterTurn(translationMesh) : translationMesh,
        .OverlapPolicy = InitialOverlapPolicy::Report,
    };
}

inline bool AreCastResultsEqual(const ConvexCastResult& first, const ConvexCastResult& second) noexcept
{
    return first.HasHit == second.HasHit && first.Fraction == second.Fraction &&
           first.DistanceMeters == second.DistanceMeters &&
           first.HasStartedOverlapping == second.HasStartedOverlapping && first.HasNormal == second.HasNormal &&
           first.NormalMesh == second.NormalMesh && first.HasWitness == second.HasWitness &&
           first.WitnessPositionMesh == second.WitnessPositionMesh && first.TriangleIndex == second.TriangleIndex;
}

inline bool IsExpectedWitness(const ConvexCastResult& result, bool shouldTransform, float64 toleranceMeters) noexcept
{
    // The vertical line at x = z = 0 projects inside the original triangle, to the origin.
    const Vector3d expectedMesh = shouldTransform == true ? OFFSET_MESH : Vector3d{};
    return result.HasWitness == true && math::Length(result.WitnessPositionMesh - expectedMesh) <= toleranceMeters;
}

inline bool IsExpectedFaceNormal(const ConvexCastResult& result, bool shouldTransform) noexcept
{
    const Vector3d expectedMesh = shouldTransform == true ? RotateQuarterTurn(FACE_NORMAL_MESH) : FACE_NORMAL_MESH;
    return result.HasNormal == true && math::Length(result.NormalMesh - expectedMesh) <= CONVEX_CAST_RELATIVE_TOLERANCE;
}

inline constexpr usize HULL_VERTEX_COUNT = 4;
inline constexpr StaticArray<Vector3, HULL_VERTEX_COUNT> HULL_SHAPE{
    Vector3{0, -0.5f, 0.5f},
    Vector3{-0.5f, 0.5f, -0.5f},
    Vector3{0.5f, 0.5f, -0.5f},
    Vector3{0, 0.5f, 0},
};
inline constexpr float64 HULL_TRAVEL_METERS = 4.0;
inline constexpr float64 HULL_START_METERS = 2.0;
inline constexpr float64 HULL_GRAZE_Z_METERS = EDGE_Z_METERS - 0.5;

struct ContactInterval final
{
    float64 Entry = 1.0;
    float64 Exit = 0.0;

    bool operator==(const ContactInterval&) const noexcept = default;
};

struct HullCase final
{
    const char* Name;
    float64 PositionZMesh;
    ContactInterval ExpectedInterval;
};

inline constexpr float64 HULL_ENTRY_FRACTION = (HULL_START_METERS - 0.5) / HULL_TRAVEL_METERS;
inline constexpr float64 HULL_FACE_EXIT_FRACTION = (HULL_START_METERS + 0.5) / HULL_TRAVEL_METERS;
inline constexpr usize HULL_CASE_COUNT = 4;
// At z = 0, the top and bottom of the hull both cross the triangle interior. At z = -1.5,
// only the bottom vertex can touch the z = -1 edge. Moving inward by d lets that edge
// cross the hull for another 2*d meters of vertical travel (the adjacent slope is 1/2).
inline constexpr StaticArray<HullCase, HULL_CASE_COUNT> HULL_CASES{
    HullCase{"face entry", 0.0, {HULL_ENTRY_FRACTION, HULL_FACE_EXIT_FRACTION}},
    HullCase{"vertex-edge graze", HULL_GRAZE_Z_METERS, {HULL_ENTRY_FRACTION, HULL_ENTRY_FRACTION}},
    HullCase{"inside edge beyond the ambiguity band",
             HULL_GRAZE_Z_METERS + OUTSIDE_BAND_METERS,
             {HULL_ENTRY_FRACTION, HULL_ENTRY_FRACTION + 2.0 * OUTSIDE_BAND_METERS / HULL_TRAVEL_METERS}},
    HullCase{"outside edge beyond the ambiguity band", HULL_GRAZE_Z_METERS - OUTSIDE_BAND_METERS, {}},
};

inline ContactInterval ClipHullSweep(Vector3d startMesh, Vector3d translationMesh) noexcept
{
    // Thanks to Wesley Cox, Lyndon While and Mark Reynolds, "A Review of Methods to Compute Minkowski
    // Operations for Geometric Overlap Detection", IEEE TVCG 27(8), pp. 3377–3396, doi:10.1109/TVCG.2020.2976922.
    // Use the explicit configuration obstacle T - H. Every facet contains three noncollinear pair points.
    // All pair coordinates and the supporting-plane sign tests below are exact binary rationals.
    constexpr usize POINT_COUNT = TRIANGLE_CORNER_COUNT * HULL_VERTEX_COUNT;
    StaticArray<Vector3d, POINT_COUNT> pointsMesh{};
    usize count = 0;
    for (const Vector3 cornerMesh : TRIANGLE_MESH)
    {
        for (const Vector3 vertexShape : HULL_SHAPE)
        {
            pointsMesh[count++] = WidenFixtureVertex(cornerMesh) - WidenFixtureVertex(vertexShape);
        }
    }
    ContactInterval interval{0.0, 1.0};
    for (usize first = 0; first < POINT_COUNT; ++first)
    {
        const Vector3d pointMesh = pointsMesh[first];
        for (usize second = first + 1; second < POINT_COUNT; ++second)
        {
            for (usize third = second + 1; third < POINT_COUNT; ++third)
            {
                Vector3d normalMesh = math::Cross(pointsMesh[second] - pointMesh, pointsMesh[third] - pointMesh);
                bool hasPositive = false;
                bool hasNegative = false;
                for (const Vector3d candidateMesh : pointsMesh)
                {
                    const float64 side = math::Dot(normalMesh, candidateMesh - pointMesh);
                    hasPositive = hasPositive == true || side > 0.0;
                    hasNegative = hasNegative == true || side < 0.0;
                }
                if (hasPositive == hasNegative)
                {
                    continue; // The plane cuts the hull or the triple is collinear.
                }
                if (hasPositive == true)
                {
                    normalMesh = -normalMesh;
                }
                const float64 offset = math::Dot(normalMesh, startMesh - pointMesh);
                const float64 rate = math::Dot(normalMesh, translationMesh);
                if (rate < 0.0)
                {
                    interval.Entry = math::Max(interval.Entry, -offset / rate);
                }
                else if (rate > 0.0)
                {
                    interval.Exit = math::Min(interval.Exit, -offset / rate);
                }
                else if (offset > 0.0)
                {
                    return {};
                }
            }
        }
    }
    return interval.Entry <= interval.Exit ? interval : ContactInterval{};
}

inline ExpectedContact MakeHullExpectation(ContactInterval interval) noexcept
{
    if (interval.Entry > interval.Exit || interval.Entry >= 1.0)
    {
        return {};
    }
    const float64 distanceMeters = interval.Entry * HULL_TRAVEL_METERS;
    return {true, false, distanceMeters - AMBIGUITY_METERS, distanceMeters + AMBIGUITY_METERS};
}

inline ConvexCastInput MakeHullInput(const HullCase& fixture, const ConvexHull& hull) noexcept
{
    return
    {
        .Shape = MakeHullShape(hull),
        .PositionMesh = {0, HULL_START_METERS, fixture.PositionZMesh},
        .TranslationMesh = {0, -HULL_TRAVEL_METERS, 0},
    };
}
} // namespace ludus::physics::collision::test::boundary
