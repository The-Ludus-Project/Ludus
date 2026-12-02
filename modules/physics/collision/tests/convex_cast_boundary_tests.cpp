#include "../../../../tests/support/convex_cast_boundary_fixture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>
#include <ludus/physics/collision/triangle_mesh.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::physics::collision;
using namespace ludus::physics::collision::test::boundary;
namespace math = ludus::foundation::math;

namespace
{
void CheckContact(const ConvexCastResult& result, const ExpectedContact& expected, float64 travelMeters)
{
    CHECK(result.HasHit == expected.HasHit);
    if (result.HasHit != expected.HasHit)
    {
        return;
    }
    CHECK(result.HasStartedOverlapping == expected.HasStartedOverlapping);
    CHECK(result.DistanceMeters >= expected.EarliestDistanceMeters);
    CHECK(result.DistanceMeters <= expected.LatestDistanceMeters);
    CHECK(result.Fraction >= expected.EarliestDistanceMeters / travelMeters);
    CHECK(result.Fraction <= expected.LatestDistanceMeters / travelMeters);
    if (expected.HasHit == false || expected.HasStartedOverlapping == true)
    {
        CHECK(result.HasNormal == false);
        CHECK(result.HasWitness == false);
        CHECK(result.TriangleIndex == (expected.HasHit == true ? 0U : INVALID_TRIANGLE_INDEX));
    }
    else
    {
        CHECK(result.TriangleIndex == 0);
        CHECK(result.Fraction < 1.0);
    }
}

void CheckSphereCase(const TriangleMesh& mesh,
                     const SphereCase& fixture,
                     bool shouldTransform,
                     StaticArray<ConvexCastResult, TRAVERSALS.GetSize()>& outResults)
{
    ConvexCastInput input = MakeSphereInput(fixture, shouldTransform);
    const Vector3d startMesh = input.PositionMesh;
    const Vector3d sweepMesh = input.TranslationMesh;
    INFO(fixture.Name << " sphere radius=" << SPHERE_RADIUS_METERS << " start=(" << startMesh.X << ',' << startMesh.Y
                      << ',' << startMesh.Z << ") sweep=(" << sweepMesh.X << ',' << sweepMesh.Y << ',' << sweepMesh.Z
                      << ')');
    INFO("Triangle (-2,0,-1), (0,0,2), (2,0,-1). Rotation (x,-z,y), offset ("
         << OFFSET_MESH.X << ',' << OFFSET_MESH.Y << ',' << OFFSET_MESH.Z << ") applied=" << shouldTransform);
    for (usize index = 0; index < TRAVERSALS.GetSize(); ++index)
    {
        input.Traversal = TRAVERSALS[index];
        INFO("traversal=" << (input.Traversal == QueryTraversal::Hierarchy ? "hierarchy" : "all triangles"));
        ConvexCastResult& result = outResults[index];
        REQUIRE(mesh.CastConvexClosest(input, result) == Status::Success);
    }
    // Establish agreement even in the fault-injection build, before testing either answer independently.
    REQUIRE(AreCastResultsEqual(outResults[0], outResults[1]) == true);
    SUCCEED("both traversals agree for " << fixture.Name << ", transformed=" << shouldTransform);
    for (usize index = 0; index < TRAVERSALS.GetSize(); ++index)
    {
        INFO("traversal=" << (TRAVERSALS[index] == QueryTraversal::Hierarchy ? "hierarchy" : "all triangles"));
        if (fixture.ShouldTransform == true)
        {
            INFO("travel minus distance to the exact face contact="
                 << fixture.TravelMeters - (fixture.StartMesh.Y - SPHERE_RADIUS_METERS) << " m");
        }
        const ConvexCastResult& result = outResults[index];
        CheckContact(result, fixture.Expected, fixture.TravelMeters);
        if (fixture.ShouldCheckFaceGeometry == true)
        {
            const float64 tolerance = GetSphereContactTolerance(fixture.StartMesh, fixture.TravelMeters);
            CHECK(IsExpectedFaceNormal(result, shouldTransform) == true);
            CHECK(IsExpectedWitness(result, shouldTransform, tolerance) == true);
            if (fixture.ShouldTransform == true)
            {
                // Inject only a witness error by moving the point within the triangle plane.
                ConvexCastResult displaced = result;
                displaced.WitnessPositionMesh.X += SPHERE_RADIUS_METERS;
                CHECK(IsExpectedWitness(displaced, shouldTransform, tolerance) == false);
            }
        }
    }
}
} // namespace

TEST_CASE("Convex sphere casts resolve analytic sweep boundaries",
          "[collision][convex][oracle][convex-sphere-boundary]")
{
    TriangleMesh mesh;
    TriangleMesh transformed;
    REQUIRE(TryCookTriangle(false, mesh) == true);
    REQUIRE(TryCookTriangle(true, transformed) == true);
    for (const SphereCase& fixture : MakeSphereCases())
    {
        INFO(fixture.Name);
        StaticArray<ConvexCastResult, TRAVERSALS.GetSize()> originalResults{};
        CheckSphereCase(mesh, fixture, false, originalResults);
        if (fixture.ShouldTransform == true)
        {
            StaticArray<ConvexCastResult, TRAVERSALS.GetSize()> transformedResults{};
            CheckSphereCase(transformed, fixture, true, transformedResults);
            const float64 tolerance = GetSphereContactTolerance(fixture.StartMesh, fixture.TravelMeters);
            for (usize index = 0; index < TRAVERSALS.GetSize(); ++index)
            {
                INFO("rotation (x,-z,y), offset (0.5,-0.5,0.25), traversal="
                     << (TRAVERSALS[index] == QueryTraversal::Hierarchy ? "hierarchy" : "all triangles"));
                const ConvexCastResult& original = originalResults[index];
                const ConvexCastResult& rotated = transformedResults[index];
                CHECK(rotated.HasHit == original.HasHit);
                CHECK(rotated.HasStartedOverlapping == original.HasStartedOverlapping);
                CHECK(math::Abs(rotated.DistanceMeters - original.DistanceMeters) <= tolerance);
                CHECK(math::Abs(rotated.Fraction - original.Fraction) <= tolerance / fixture.TravelMeters);
            }
        }
    }
}

TEST_CASE("Convex hull casts match an explicit configuration obstacle",
          "[collision][convex][oracle][convex-hull-boundary]")
{
    TriangleMesh mesh;
    REQUIRE(TryCookTriangle(false, mesh) == true);
    ConvexHull hull;
    REQUIRE(ConvexHull::TryCook({ .PointsShape = HULL_SHAPE }, hull).Result == Status::Success);
    for (const HullCase& fixture : HULL_CASES)
    {
        ConvexCastInput input = MakeHullInput(fixture, hull);
        const ContactInterval interval = ClipHullSweep(input.PositionMesh, input.TranslationMesh);
        INFO(fixture.Name << " hull origin=(0," << HULL_START_METERS << ',' << fixture.PositionZMesh << ") sweep=(0,-"
                          << HULL_TRAVEL_METERS << ",0) closed interval=[" << interval.Entry << ',' << interval.Exit
                          << ']');
        CHECK(interval == fixture.ExpectedInterval);
        const ExpectedContact expected = MakeHullExpectation(interval);
        StaticArray<ConvexCastResult, TRAVERSALS.GetSize()> results{};
        for (usize index = 0; index < TRAVERSALS.GetSize(); ++index)
        {
            input.Traversal = TRAVERSALS[index];
            INFO("traversal=" << (input.Traversal == QueryTraversal::Hierarchy ? "hierarchy" : "all triangles"));
            REQUIRE(mesh.CastConvexClosest(input, results[index]) == Status::Success);
            CheckContact(results[index], expected, HULL_TRAVEL_METERS);
        }
        CHECK(AreCastResultsEqual(results[0], results[1]) == true);
        SUCCEED("config obstacle " << fixture.Name << " entry=" << interval.Entry << " exit=" << interval.Exit);
    }
}
