#pragma once

// Checked edge construction (scene_edge_hit.slang, issue 3941): raw GPU records of the edge_hit fixture against the
// CPU twin (scene_edge_hit.h) on the same packed scene and the same requests. Classifications, face identities,
// instances, generations and hierarchy cost match exactly; the error bound matches within binary32 rounding of the
// shader's sum (EDGE_HIT_ERROR_RELATIVE_TOLERANCE), and no case charges a ray query. Test-only; each suite cooks the
// configurations its backend runs.

#include "../src/internal/reference_data.h"
#include "../src/internal/scene_edge_hit.h"
#include "edge_hit_cases.h"
#include "edge_hit_scene.h"
#include "render_graph_record_run.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
// A scene revision with both 32-bit halves nonzero, so both generation words are checked.
inline constexpr uint64 EDGE_HIT_SCENE_REVISION = (uint64{3} << 32) | 5;
inline constexpr uint32 EDGE_HIT_REVISION_HIGH_SHIFT = 32;
inline constexpr usize EDGE_HIT_RECORD_VECTORS = 7;
inline constexpr usize EDGE_HIT_RECORD_WORDS = EDGE_HIT_RECORD_VECTORS * 4;
// The shader sums three binary32 magnitudes and scales them once (four roundings) where the twin uses binary64.
inline constexpr float64 EDGE_HIT_ERROR_RELATIVE_TOLERANCE = 1e-6;
// The GPU and CPU UTD solvers place the diffraction point within this distance in metres on the unit wedge.
inline constexpr float64 EDGE_HIT_UTD_POINT_TOLERANCE = 1e-5;

// One case's record, as the fixture's EdgeHitCaseRecord lays it out.
enum class EdgeHitRecordWord : uint8
{
    Result = 0,
    Identity = 1,
    Faces = 2,
    Point = 3,
    Error = 4,
    Request = 5,
    Queries = 6,
};
struct EdgeHitRecord final
{
    StaticArray<uint32, EDGE_HIT_RECORD_WORDS> Words{};
    [[nodiscard]] uint32 Get(EdgeHitRecordWord word, uint32 component) const
    {
        return Words[usize{static_cast<uint32>(word)} * 4 + component];
    }
    [[nodiscard]] float32 GetFloat(EdgeHitRecordWord word, uint32 component) const
    {
        return std::bit_cast<float32>(Get(word, component));
    }
};

static_assert(sizeof(EdgeHitRecord) == EDGE_HIT_RECORD_WORDS * sizeof(uint32));

/// Run one cooked configuration of the edge_hit fixture and compare every record with the CPU twin.
inline void CheckEdgeHitParity(const RecordPackage& location)
{
    const EdgeHitScene source;
    Array<EdgeHitRecord> records;
    REQUIRE(records.TryResize(EDGE_HIT_CASE_COUNT) == true);
    {
        RecordRun run;
        run.Open(location);
        run.Draw(
        {
            .Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()},
            .Items = {source.Items.GetData(), source.Items.GetSize()},
            .Inputs = &source.Inputs,
            .Revision = EDGE_HIT_SCENE_REVISION,
        });
        run.Read<EdgeHitRecord>(run.FindRecordResource({ .WorkItemCount = EDGE_HIT_CASE_COUNT, .Ordinal = 0 }),
                                {records.GetData(), records.GetSize()});
    }
    const core::UniquePtr<internal::ReferenceJob> job = BuildEdgeHitReferenceScene(source);
    const internal::ReferenceSceneData& scene = job->Scene;
    const internal::EdgeHitGeneration generation{
        {static_cast<uint32>(EDGE_HIT_SCENE_REVISION),
         static_cast<uint32>(EDGE_HIT_SCENE_REVISION >> EDGE_HIT_REVISION_HIGH_SHIFT)}};

    for (uint32 index = 0; index < EDGE_HIT_CASE_COUNT; ++index)
    {
        CAPTURE(index);
        const EdgeHitRecord& record = records[index];
        CHECK(record.Get(EdgeHitRecordWord::Queries, 3) == index);
        // MakeEdgeHit and IsEdgeHitCurrent spend no ray query.
        CHECK(record.Get(EdgeHitRecordWord::Queries, 0) == 0);
        CHECK(record.Get(EdgeHitRecordWord::Queries, 1) == 0);

        // The shader built the request the C++ case table describes, from the same packed triangles.
        const EdgeHitCase testCase = MakeEdgeHitCase(scene, generation, index);
        internal::EdgeHitRequest request = testCase.Request;
        CHECK(record.Get(EdgeHitRecordWord::Request, 0) == request.TriangleIndex);
        CHECK(record.Get(EdgeHitRecordWord::Request, 1) == request.BeginCorner);
        CHECK(record.Get(EdgeHitRecordWord::Request, 2) == request.EndCorner);
        CHECK(record.Get(EdgeHitRecordWord::Request, 3) == request.StackCapacity);
        const math::Vector3 gpuPoint{record.GetFloat(EdgeHitRecordWord::Point, 0),
                                     record.GetFloat(EdgeHitRecordWord::Point, 1),
                                     record.GetFloat(EdgeHitRecordWord::Point, 2)};
        if (index == EDGE_HIT_CASE_UTD_POINT)
        {
            CHECK((record.Get(EdgeHitRecordWord::Point, 3) & EDGE_HIT_FLAG_UTD_DIFFRACTING) != 0);
            CHECK(math::Abs(static_cast<float64>(gpuPoint.X) - static_cast<float64>(request.PointWorld.X)) <=
                  EDGE_HIT_UTD_POINT_TOLERANCE);
            CHECK(math::Abs(static_cast<float64>(gpuPoint.Y) - static_cast<float64>(request.PointWorld.Y)) <=
                  EDGE_HIT_UTD_POINT_TOLERANCE);
            CHECK(math::Abs(static_cast<float64>(gpuPoint.Z) - static_cast<float64>(request.PointWorld.Z)) <=
                  EDGE_HIT_UTD_POINT_TOLERANCE);
        }
        else
        {
            for (uint32 component = 0; component < 3; ++component)
            {
                const float32 expected = component == 0
                                             ? request.PointWorld.X
                                             : (component == 1 ? request.PointWorld.Y : request.PointWorld.Z);
                CHECK(record.Get(EdgeHitRecordWord::Point, component) == std::bit_cast<uint32>(expected));
            }
        }
        // Matched inputs: the twin repeats the shader's request with the shader's own point.
        request.PointWorld = gpuPoint;
        internal::EdgeHit hit;
        internal::EdgeHitSearchCost cost;
        const internal::EdgeHitStatus status = internal::MakeEdgeHit(scene, request, hit, cost);
        CHECK(status == testCase.Expected);
        CHECK(record.Get(EdgeHitRecordWord::Result, 0) == static_cast<uint32>(status));
        CHECK(record.Get(EdgeHitRecordWord::Result, 1) == hit.FaceCount);
        if (index != EDGE_HIT_CASE_DEFAULT_STACK)
        {
            CHECK(record.Get(EdgeHitRecordWord::Result, 2) == cost.NodeVisits);
            CHECK(record.Get(EdgeHitRecordWord::Result, 3) == cost.StackPeak);
        }
        CHECK(record.Get(EdgeHitRecordWord::Identity, 0) == hit.InstanceIndex);
        CHECK(record.Get(EdgeHitRecordWord::Identity, 1) == hit.SeedTriangleIndex);
        CHECK(record.Get(EdgeHitRecordWord::Identity, 2) == hit.BeginCorner);
        CHECK(record.Get(EdgeHitRecordWord::Identity, 3) == hit.EndCorner);
        CHECK(record.Get(EdgeHitRecordWord::Faces, 0) == hit.TriangleIndices[0]);
        CHECK(record.Get(EdgeHitRecordWord::Faces, 1) == hit.TriangleIndices[1]);
        CHECK(record.Get(EdgeHitRecordWord::Faces, 2) == hit.Generation[0]);
        CHECK(record.Get(EdgeHitRecordWord::Faces, 3) == hit.Generation[1]);
        CHECK(record.Get(EdgeHitRecordWord::Error, 3) == (hit.IsValid == true ? 1U : 0U));
        const StaticArray<float64, 3> cpuError{
            {hit.PositionErrorWorld.X, hit.PositionErrorWorld.Y, hit.PositionErrorWorld.Z}};
        for (uint32 component = 0; component < 3; ++component)
        {
            const float64 gpuError = static_cast<float64>(record.GetFloat(EdgeHitRecordWord::Error, component));
            CHECK(math::Abs(gpuError - cpuError[component]) <= cpuError[component] * EDGE_HIT_ERROR_RELATIVE_TOLERANCE);
        }

        const uint32 flags = record.Get(EdgeHitRecordWord::Point, 3) & ~EDGE_HIT_FLAG_UTD_DIFFRACTING;
        const bool isReady = status == internal::EdgeHitStatus::Ready;
        const uint32 expectedFlags =
            isReady == true ? EDGE_HIT_FLAG_POINT_UNCHANGED | EDGE_HIT_FLAG_CURRENT : EDGE_HIT_FLAG_OUTPUT_CLEARED;
        CHECK(flags == expectedFlags);
        CHECK(internal::IsEdgeHitCurrent(scene, generation, hit) == isReady);
    }
}
} // namespace ludus::graphics::renderer::testing
