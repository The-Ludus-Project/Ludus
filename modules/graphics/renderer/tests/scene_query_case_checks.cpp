#include "scene_query_case_checks.h"

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "scene_query_cases.h"
#include "scene_query_oracle.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cmath>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace
{
constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
constexpr uint64 SCENE_REVISION = SCENE_QUERY_CASE_REVISION;
constexpr uint32 SOURCE_HIGH_SHIFT = 32;
constexpr uint32 INVALID_INDEX = ~uint32{0};
constexpr uint32 TRIANGLE_VIEW = LUDUS_SCENE_REPRESENTATION_TRIANGLES;
constexpr uint32 RESULT_MISS = 0;
constexpr uint32 RESULT_SURFACE = 1;
constexpr uint32 RESULT_FAILURE = 2;
// float32 traversal against the float64 oracle: distances and barycentrics of these unit-scale planes.
constexpr float64 DISTANCE_TOLERANCE = 1e-5;
constexpr float64 OFFSET_DISTANCE_TOLERANCE = 1e-3;
constexpr float64 BARYCENTRIC_TOLERANCE = 1e-5;
// Oracle near bound for the receiver-offset visibility segments, in metres.
constexpr float64 RECEIVER_OFFSET = 1e-3;

enum class RecordWord : uint8
{
    Diagnostics = 0,
    Header = 1,
    Identity = 2,
    Payload = 3,
    Extra = 4,
};
uint32 Get(const CaseRecord& record, RecordWord word, uint32 component)
{
    return record.Get(static_cast<uint32>(word), component);
}

// Surface and visibility queries a case charged.
struct QueryCounts final
{
    uint32 Surface = 0;
    uint32 Visibility = 0;
};
// What the oracle expects of one case.
enum class RecordKind : uint8
{
    Surface, ///< An encoded triangle interaction.
    Miss,    ///< An encoded miss.
    Failure, ///< An encoded failure, also for a Surface result without an interaction (visibility).
};
struct Expectation final
{
    uint32 Status = RESULT_MISS;
    uint32 Failure = SCENE_QUERY_NO_FAILURE;
    uint32 SurfaceQueries = 0;
    uint32 VisibilityQueries = 0;
    RecordKind Record = RecordKind::Miss;
    SceneQueryOracleHit Hit{};
    float64 DistanceTolerance = DISTANCE_TOLERANCE;
    uint32 Flags = 0;
};

SceneQueryOracleRay MakeDownRay(float64 x, float64 y, float64 minimumWorld, float64 maximumWorld)
{
    return {{x, y, SCENE_QUERY_RAY_TOP_Z}, {0, 0, -1}, minimumWorld, maximumWorld};
}
StaticArray<uint32, SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> Exclude(uint32 triangle = INVALID_INDEX)
{
    return {{triangle, INVALID_INDEX}};
}

void CheckRecord(const internal::ReferenceSceneData& scene,
                 const CaseRecord& record,
                 uint32 index,
                 const Expectation& expected,
                 uint32 sampleIndex)
{
    CAPTURE(index);
    CHECK(Get(record, RecordWord::Diagnostics, 0) == expected.Status);
    CHECK(Get(record, RecordWord::Diagnostics, 1) == expected.Failure);
    CHECK(Get(record, RecordWord::Diagnostics, 2) == expected.SurfaceQueries);
    CHECK(Get(record, RecordWord::Diagnostics, 3) == expected.VisibilityQueries);
    CHECK((Get(record, RecordWord::Extra, 0) & expected.Flags) == expected.Flags);
    CHECK(Get(record, RecordWord::Header, 1) == static_cast<uint32>(SCENE_REVISION));
    CHECK(Get(record, RecordWord::Header, 2) == static_cast<uint32>(SCENE_REVISION >> SOURCE_HIGH_SHIFT));
    CHECK(Get(record, RecordWord::Header, 3) == sampleIndex);
    CHECK(Get(record, RecordWord::Identity, 0) == index);
    if (expected.Record != RecordKind::Surface)
    {
        const uint32 result = expected.Record == RecordKind::Miss ? RESULT_MISS : RESULT_FAILURE;
        CHECK(Get(record, RecordWord::Header, 0) ==
              MakeSceneHitRecordHeader(result, LUDUS_SCENE_HIT_CODEC_NONE, 0, false, TRIANGLE_VIEW));
        CHECK(Get(record, RecordWord::Identity, 1) == INVALID_INDEX);
        CHECK(Get(record, RecordWord::Identity, 2) == INVALID_INDEX);
        CHECK(Get(record, RecordWord::Identity, 3) == 0);
        for (uint32 component = 0; component < 4; ++component)
        {
            CHECK(Get(record, RecordWord::Payload, component) == 0);
        }
        return;
    }
    REQUIRE(expected.Hit.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE);
    const internal::ReferenceTriangle& triangle = scene.Triangles[expected.Hit.Triangle];
    CHECK(Get(record, RecordWord::Header, 0) == MakeSceneHitRecordHeader(RESULT_SURFACE,
                                                                         LUDUS_SCENE_HIT_CODEC_TRIANGLE,
                                                                         LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS,
                                                                         expected.Hit.IsFrontFace,
                                                                         TRIANGLE_VIEW));
    // Identity is exact: the generation-scoped packed triangle and its owning instance.
    CHECK(Get(record, RecordWord::Identity, 1) == triangle.ShaderInstance);
    CHECK(Get(record, RecordWord::Identity, 2) == expected.Hit.Triangle);
    const float64 distance = static_cast<float64>(std::bit_cast<float32>(Get(record, RecordWord::Identity, 3)));
    CHECK(math::Abs(distance - expected.Hit.DistanceWorld) <= expected.DistanceTolerance);
    const float64 u = static_cast<float64>(std::bit_cast<float32>(Get(record, RecordWord::Payload, 0)));
    const float64 v = static_cast<float64>(std::bit_cast<float32>(Get(record, RecordWord::Payload, 1)));
    CHECK(math::Abs(u - expected.Hit.BarycentricU) <= BARYCENTRIC_TOLERANCE);
    CHECK(math::Abs(v - expected.Hit.BarycentricV) <= BARYCENTRIC_TOLERANCE);
    CHECK(Get(record, RecordWord::Payload, 2) == 0);
    CHECK(Get(record, RecordWord::Payload, 3) == 0);
}

uint64 GetSource(const internal::ReferenceSceneData& scene, uint32 triangle)
{
    return scene.Triangles[triangle].ShaderSourceId;
}

} // namespace

void CheckSceneQueryCases(const Array<CaseRecord>& records, const SceneQueryScene& source, bool hasPackedTieOrder)
{
    REQUIRE(records.GetSize() == SCENE_QUERY_CASE_COUNT);
    RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<internal::ReferenceJob> oracle;
    REQUIRE(internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, oracle) ==
            rhi::RasterStatus::Ready);
    const internal::ReferenceSceneData& scene = oracle->Scene;

    const float64 coveredX = SCENE_QUERY_COVERED_X;
    const float64 holeX = SCENE_QUERY_HOLE_X;
    const float64 wallDistance = SCENE_QUERY_RAY_TOP_Z - SCENE_QUERY_WALL_Z;
    const float64 maskedDistance = SCENE_QUERY_RAY_TOP_Z - SCENE_QUERY_MASKED_Z;
    const auto trace = [&scene](const SceneQueryOracleRay& ray, uint32 excluded = INVALID_INDEX) {
        return TraceSceneQueryOracle(scene, ray, Exclude(excluded), false);
    };
    const auto isBlocked = [&scene](const SceneQueryOracleRay& ray, uint32 excluded = INVALID_INDEX) {
        return TraceSceneQueryOracle(scene, ray, Exclude(excluded), true).Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE;
    };
    const auto closest = [](const SceneQueryOracleHit& hit, uint32 surfaceQueries) {
        Expectation expected;
        expected.SurfaceQueries = surfaceQueries;
        expected.Hit = hit;
        const bool isHit = hit.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE;
        expected.Status = isHit == true ? RESULT_SURFACE : RESULT_MISS;
        expected.Record = isHit == true ? RecordKind::Surface : RecordKind::Miss;
        return expected;
    };
    const auto visibility = [](bool isOccluded, uint32 surfaceQueries) {
        Expectation expected;
        expected.SurfaceQueries = surfaceQueries;
        expected.VisibilityQueries = 1;
        expected.Status = isOccluded == true ? RESULT_SURFACE : RESULT_MISS;
        expected.Record = isOccluded == true ? RecordKind::Failure : RecordKind::Miss;
        return expected;
    };
    const auto failed = [](uint32 reason, QueryCounts counts) {
        Expectation expected;
        expected.Status = RESULT_FAILURE;
        expected.Failure = reason;
        expected.SurfaceQueries = counts.Surface;
        expected.VisibilityQueries = counts.Visibility;
        expected.Record = RecordKind::Failure;
        return expected;
    };

    // The oracle's own reading of the scene.
    const SceneQueryOracleHit covered = trace(MakeDownRay(coveredX, 0, 0, wallDistance));
    REQUIRE(covered.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE);
    REQUIRE(GetSource(scene, covered.Triangle) == SCENE_QUERY_MASKED_SOURCE);
    REQUIRE(covered.DistanceWorld == maskedDistance);
    const SceneQueryOracleHit hole = trace(MakeDownRay(holeX, 0, 0, wallDistance));
    REQUIRE(hole.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE);
    REQUIRE(GetSource(scene, hole.Triangle) == SCENE_QUERY_WALL_SOURCE);
    const SceneQueryOracleRay tieRay = MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance);
    const SceneQueryOracleHit tie = trace(tieRay);
    REQUIRE(tie.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE);
    REQUIRE(GetSource(scene, tie.Triangle) == SCENE_QUERY_TIE_LOW_SOURCE);
    const SceneQueryOracleHit tieOther = trace(tieRay, tie.Triangle);
    REQUIRE(tieOther.Triangle != SCENE_QUERY_ORACLE_NO_TRIANGLE);
    REQUIRE(GetSource(scene, tieOther.Triangle) == SCENE_QUERY_TIE_HIGH_SOURCE);
    REQUIRE(tieOther.DistanceWorld == tie.DistanceWorld);
    // The higher source is packed first, so the v1 packed-index rule and the v2 stable rule disagree here.
    REQUIRE(tieOther.Triangle < tie.Triangle);
    SceneQueryOracleRay selfRay = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
    selfRay.OriginWorld.Z = SCENE_QUERY_MASKED_Z;

    StaticArray<Expectation, SCENE_QUERY_CASE_COUNT> expected{};
    expected[SCENE_QUERY_CASE_MASK_COVERED] = closest(covered, 1);
    expected[SCENE_QUERY_CASE_MASK_HOLE] = closest(hole, 1);
    expected[SCENE_QUERY_CASE_TIE] = closest(tie, 1);
    expected[SCENE_QUERY_CASE_TIE_EXCLUDED] = closest(tieOther, 2);
    expected[SCENE_QUERY_CASE_MISS] =
        closest(trace(MakeDownRay(SCENE_QUERY_MISS_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH)), 1);
    expected[SCENE_QUERY_CASE_INTERVAL_INCLUSIVE] = closest(trace(MakeDownRay(coveredX, 0, 0, maskedDistance)), 1);
    const float32 belowDistance = std::nextafter(static_cast<float32>(maskedDistance), 0.0F);
    expected[SCENE_QUERY_CASE_INTERVAL_BELOW] =
        closest(trace(MakeDownRay(coveredX, 0, 0, static_cast<float64>(belowDistance))), 1);
    expected[SCENE_QUERY_CASE_INTERVAL_MINIMUM] =
        closest(trace(MakeDownRay(coveredX, 0, SCENE_QUERY_PAST_MASK_DISTANCE, wallDistance)), 1);
    expected[SCENE_QUERY_CASE_SELF] = closest(trace(selfRay), 1);
    expected[SCENE_QUERY_CASE_SELF_EXCLUDED] = closest(trace(selfRay, covered.Triangle), 2);
    expected[SCENE_QUERY_CASE_SPAWN] = closest(trace(selfRay, covered.Triangle), 2);
    expected[SCENE_QUERY_CASE_SPAWN].DistanceTolerance = OFFSET_DISTANCE_TOLERANCE;
    expected[SCENE_QUERY_CASE_VISIBILITY_CLEAR] =
        visibility(isBlocked(MakeDownRay(coveredX, 0, 0, SCENE_QUERY_CLEAR_LENGTH)), 0);
    expected[SCENE_QUERY_CASE_VISIBILITY_BLOCKED] =
        visibility(isBlocked(MakeDownRay(coveredX, 0, 0, maskedDistance)), 0);
    expected[SCENE_QUERY_CASE_VISIBILITY_HOLE] =
        visibility(isBlocked(MakeDownRay(holeX, 0, 0, SCENE_QUERY_PAST_MASK_DISTANCE)), 0);
    expected[SCENE_QUERY_CASE_VISIBILITY_EXCLUDED] =
        visibility(isBlocked(MakeDownRay(coveredX, 0, 0, SCENE_QUERY_PAST_MASK_DISTANCE), covered.Triangle), 1);
    const SceneQueryOracleRay upFromWall{{holeX, 0, SCENE_QUERY_WALL_Z},
                                         {0, 0, 1},
                                         RECEIVER_OFFSET,
                                         SCENE_QUERY_LIGHT_ABOVE_Z - SCENE_QUERY_WALL_Z - RECEIVER_OFFSET};
    expected[SCENE_QUERY_CASE_INTERACTION_VISIBLE] = visibility(isBlocked(upFromWall), 1);
    const SceneQueryOracleRay downFromMask{{coveredX, 0, SCENE_QUERY_MASKED_Z},
                                           {0, 0, -1},
                                           RECEIVER_OFFSET,
                                           SCENE_QUERY_MASKED_Z - SCENE_QUERY_LIGHT_BELOW_Z - RECEIVER_OFFSET};
    expected[SCENE_QUERY_CASE_INTERACTION_BLOCKED] = visibility(isBlocked(downFromMask), 1);
    // The fixture manifest's scene_interface budgets: four surface and two visibility queries.
    constexpr uint32 SURFACE_BUDGET = 4;
    constexpr uint32 VISIBILITY_BUDGET = 2;
    expected[SCENE_QUERY_CASE_SURFACE_BUDGET] = failed(LUDUS_SCENE_FAILURE_SURFACE_BUDGET, {SURFACE_BUDGET, 0});
    expected[SCENE_QUERY_CASE_VISIBILITY_BUDGET] =
        failed(LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET, {0, VISIBILITY_BUDGET});
    expected[SCENE_QUERY_CASE_RECORD_ROUND_TRIP] = closest(covered, 1);
    expected[SCENE_QUERY_CASE_RECORD_ROUND_TRIP].Flags = SCENE_QUERY_FLAG_ROUND_TRIP_EQUAL;
    expected[SCENE_QUERY_CASE_RECORD_MISS] = closest({}, 1);
    for (const uint32 index : {SCENE_QUERY_CASE_RECORD_GENERATION,
                               SCENE_QUERY_CASE_RECORD_CODEC,
                               SCENE_QUERY_CASE_RECORD_PAYLOAD_COUNT,
                               SCENE_QUERY_CASE_RECORD_PAYLOAD_WORD,
                               SCENE_QUERY_CASE_RECORD_BARYCENTRIC,
                               SCENE_QUERY_CASE_RECORD_RESERVED,
                               SCENE_QUERY_CASE_RECORD_PRIMITIVE,
                               SCENE_QUERY_CASE_RECORD_INSTANCE,
                               SCENE_QUERY_CASE_RECORD_EMPTY_VIEW})
    {
        // The row keeps the record as written; the reader's mutation of it fails with HitRecord.
        expected[index] = failed(LUDUS_SCENE_FAILURE_HIT_RECORD, {1, 0});
        expected[index].Record = RecordKind::Surface;
        expected[index].Hit = covered;
    }
    for (const uint32 index :
         {SCENE_QUERY_CASE_RECORD_SAMPLE, SCENE_QUERY_CASE_RECORD_SLOT, SCENE_QUERY_CASE_RECORD_ZERO})
    {
        expected[index] = failed(LUDUS_SCENE_FAILURE_STORED_RECORD, {1, 0});
        expected[index].Record = RecordKind::Surface;
        expected[index].Hit = covered;
    }
    for (const uint32 index : {SCENE_QUERY_CASE_RECORD_FAILURE,
                               SCENE_QUERY_CASE_ENCODE_KIND,
                               SCENE_QUERY_CASE_ENCODE_CODEC,
                               SCENE_QUERY_CASE_ENCODE_PAYLOAD,
                               SCENE_QUERY_CASE_ENCODE_GENERATION,
                               SCENE_QUERY_CASE_ENCODE_DISTANCE,
                               SCENE_QUERY_CASE_ENCODE_VIEW})
    {
        expected[index] = failed(LUDUS_SCENE_FAILURE_STORED_RECORD, {1, 0});
    }
    expected[SCENE_QUERY_CASE_STALE_EXCLUSION] = failed(LUDUS_SCENE_FAILURE_HIT_RECORD, {1, 0});
    expected[SCENE_QUERY_CASE_UNKNOWN_EXCLUSION] = failed(LUDUS_SCENE_FAILURE_HIT_RECORD, {1, 0});
    expected[SCENE_QUERY_CASE_STALE_INTERACTION] = failed(LUDUS_SCENE_FAILURE_HIT_RECORD, {1, 0});
    expected[SCENE_QUERY_CASE_ADAPTER] = closest(covered, 1);
    expected[SCENE_QUERY_CASE_ADAPTER].Flags = SCENE_QUERY_FLAG_ADAPTER_TRIANGLE | SCENE_QUERY_FLAG_ADAPTER_MATERIAL |
                                               SCENE_QUERY_FLAG_ADAPTER_EMISSION | SCENE_QUERY_FLAG_TRIANGLE_ACCESS;
    expected[SCENE_QUERY_CASE_ADAPTER_UNKNOWN] = failed(LUDUS_SCENE_FAILURE_INTERFACE_VERSION, {1, 0});
    // A v1 query on a view that admits another representation could lose its instances: it fails before charging.
    expected[SCENE_QUERY_CASE_V1_MIXED_CLOSEST] = failed(LUDUS_SCENE_FAILURE_INTERFACE_VERSION, {0, 0});
    expected[SCENE_QUERY_CASE_V1_MIXED_VISIBILITY] = failed(LUDUS_SCENE_FAILURE_INTERFACE_VERSION, {0, 0});
    expected[SCENE_QUERY_CASE_V2_UNKNOWN_VIEW] = failed(LUDUS_SCENE_FAILURE_INVALID_ARGUMENT, {0, 0});
    expected[SCENE_QUERY_CASE_EMPTY_VIEW] = closest({}, 1);
    expected[SCENE_QUERY_CASE_V1_TIE] = closest({}, 1);
    expected[SCENE_QUERY_CASE_V1_TIE].Status = RESULT_SURFACE;
    expected[SCENE_QUERY_CASE_V1_TIE].Record = RecordKind::Failure;

    // Every row of one frame carries the frame's sample index.
    const uint32 sampleIndex = Get(records[0], RecordWord::Header, 3);
    for (uint32 index = 0; index < SCENE_QUERY_CASE_COUNT; ++index)
    {
        CheckRecord(scene, records[index], index, expected[index], sampleIndex);
    }
    // The v2 tie winner is the lower stable source, packed second.
    CHECK(GetSource(scene, Get(records[SCENE_QUERY_CASE_TIE], RecordWord::Identity, 2)) == SCENE_QUERY_TIE_LOW_SOURCE);
    // v1 keeps its own rule: the lowest packed triangle for the compute strategies.
    const uint32 v1Source = Get(records[SCENE_QUERY_CASE_V1_TIE], RecordWord::Extra, 2);
    if (hasPackedTieOrder == true)
    {
        CHECK(Get(records[SCENE_QUERY_CASE_V1_TIE], RecordWord::Extra, 1) == tieOther.Triangle);
        CHECK(v1Source == SCENE_QUERY_TIE_HIGH_SOURCE);
    }
    else
    {
        CHECK((v1Source == SCENE_QUERY_TIE_HIGH_SOURCE || v1Source == SCENE_QUERY_TIE_LOW_SOURCE) == true);
    }
}
} // namespace ludus::graphics::renderer::testing
