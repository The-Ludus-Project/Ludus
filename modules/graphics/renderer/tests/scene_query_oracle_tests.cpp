// CPU checks of the scene query v2 oracle (scene_query_oracle.h) and the hit record layout (scene_query_layout.h) on
// the parity fixture's scene, independent of a GPU: the GPU parity test (render_graph_scene_query_tests.cpp) trusts
// both.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "scene_query_cases.h"
#include "scene_query_oracle.h"
#include "scene_query_scene.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace testing = ludus::graphics::renderer::testing;

namespace
{
constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
constexpr uint32 WORD_BYTES = 16;
constexpr uint32 NO_TRIANGLE = testing::SCENE_QUERY_ORACLE_NO_TRIANGLE;

// Header fields must not overlap one another or the reserved bits, and must cover the word.
constexpr uint32 GetFieldBits(uint32 mask, uint32 shift)
{
    return mask << shift;
}
constexpr uint32 HEADER_FIELDS[] = {
    LUDUS_SCENE_HIT_HEADER_REVISION_MASK,
    GetFieldBits(LUDUS_SCENE_HIT_HEADER_RESULT_MASK, LUDUS_SCENE_HIT_HEADER_RESULT_SHIFT),
    LUDUS_SCENE_HIT_HEADER_RESERVED_BITS,
    GetFieldBits(LUDUS_SCENE_HIT_HEADER_CODEC_MASK, LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT),
    GetFieldBits(LUDUS_SCENE_HIT_HEADER_PAYLOAD_MASK, LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT),
    LUDUS_SCENE_HIT_HEADER_FRONT_FACE,
    GetFieldBits(LUDUS_SCENE_HIT_HEADER_VIEW_MASK, LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT),
};
constexpr bool AreHeaderFieldsDisjoint()
{
    uint32 covered = 0;
    for (const uint32 field : HEADER_FIELDS)
    {
        if ((covered & field) != 0)
        {
            return false;
        }
        covered |= field;
    }
    return covered == ~uint32{0};
}
static_assert(AreHeaderFieldsDisjoint() == true);
static_assert(LUDUS_SCENE_HIT_RECORD_BYTES == LUDUS_SCENE_HIT_RECORD_WORDS * WORD_BYTES);
static_assert(LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS <= LUDUS_SCENE_HIT_PAYLOAD_CAPACITY);
static_assert(LUDUS_SCENE_HIT_PAYLOAD_CAPACITY <= LUDUS_SCENE_HIT_HEADER_PAYLOAD_MASK);
static_assert(LUDUS_SCENE_REPRESENTATION_TRIANGLES <= LUDUS_SCENE_HIT_HEADER_VIEW_MASK);
static_assert(LUDUS_SCENE_HIT_RECORD_REVISION != 0, "a zeroed record must never decode");
static_assert(LUDUS_SCENE_FAILURE_HIT_RECORD < LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
static_assert(static_cast<uint32>(renderer::RenderGraphFailureReason::HitRecord) == LUDUS_SCENE_FAILURE_HIT_RECORD);

testing::SceneQueryOracleRay MakeDownRay(float64 x, float64 y, float64 minimumWorld, float64 maximumWorld)
{
    return {{x, y, SCENE_QUERY_RAY_TOP_Z}, {0, 0, -1}, minimumWorld, maximumWorld};
}
StaticArray<uint32, testing::SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> Exclude(uint32 triangle = NO_TRIANGLE)
{
    return {{triangle, NO_TRIANGLE}};
}
} // namespace

TEST_CASE("Scene query v2 oracle resolves masks, ties, intervals and exclusions", "[renderer][scene-query-v2]")
{
    const testing::SceneQueryScene source;
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, job) ==
            ludus::graphics::rhi::RasterStatus::Ready);
    const renderer::internal::ReferenceSceneData& scene = job->Scene;
    const auto trace = [&scene](const testing::SceneQueryOracleRay& ray, uint32 excluded = NO_TRIANGLE) {
        return testing::TraceSceneQueryOracle(scene, ray, Exclude(excluded), false);
    };
    const auto getSource = [&scene](uint32 triangle) { return scene.Triangles[triangle].ShaderSourceId; };
    const float64 wallDistance = SCENE_QUERY_RAY_TOP_Z - SCENE_QUERY_WALL_Z;
    const float64 maskedDistance = SCENE_QUERY_RAY_TOP_Z - SCENE_QUERY_MASKED_Z;

    // The covered triangle stops the ray; the hole lets it reach the wall.
    const testing::SceneQueryOracleHit covered = trace(MakeDownRay(SCENE_QUERY_COVERED_X, 0, 0, wallDistance));
    REQUIRE(covered.Triangle != NO_TRIANGLE);
    CHECK(getSource(covered.Triangle) == SCENE_QUERY_MASKED_SOURCE);
    CHECK(covered.DistanceWorld == maskedDistance);
    CHECK(covered.IsFrontFace == true);
    const testing::SceneQueryOracleHit hole = trace(MakeDownRay(SCENE_QUERY_HOLE_X, 0, 0, wallDistance));
    REQUIRE(hole.Triangle != NO_TRIANGLE);
    CHECK(getSource(hole.Triangle) == SCENE_QUERY_WALL_SOURCE);
    CHECK(hole.DistanceWorld == wallDistance);
    CHECK(testing::TraceSceneQueryOracle(scene, MakeDownRay(SCENE_QUERY_HOLE_X, 0, 0, wallDistance), Exclude(), true)
              .Triangle == hole.Triangle);

    // Coincident instances: the lower stable source wins although the higher one is packed first.
    const testing::SceneQueryOracleRay tieRay = MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance);
    const testing::SceneQueryOracleHit tie = trace(tieRay);
    REQUIRE(tie.Triangle != NO_TRIANGLE);
    CHECK(getSource(tie.Triangle) == SCENE_QUERY_TIE_LOW_SOURCE);
    const testing::SceneQueryOracleHit other = trace(tieRay, tie.Triangle);
    REQUIRE(other.Triangle != NO_TRIANGLE);
    CHECK(getSource(other.Triangle) == SCENE_QUERY_TIE_HIGH_SOURCE);
    CHECK(other.Triangle < tie.Triangle);
    CHECK(other.DistanceWorld == tie.DistanceWorld);
    CHECK(testing::IsSceneQueryTieBefore(scene, tie.Triangle, other.Triangle) == true);
    CHECK(testing::IsSceneQueryTieBefore(scene, other.Triangle, tie.Triangle) == false);
    CHECK(testing::IsSceneQueryTieBefore(scene, other.Triangle, NO_TRIANGLE) == true);
    // Excluding both instances reaches the wall behind them.
    StaticArray<uint32, testing::SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> both{{tie.Triangle, other.Triangle}};
    const testing::SceneQueryOracleHit behind = testing::TraceSceneQueryOracle(scene, tieRay, both, false);
    REQUIRE(behind.Triangle != NO_TRIANGLE);
    CHECK(getSource(behind.Triangle) == SCENE_QUERY_WALL_SOURCE);

    // The interval is closed at both ends.
    CHECK(trace(MakeDownRay(SCENE_QUERY_COVERED_X, 0, 0, maskedDistance)).Triangle == covered.Triangle);
    const float64 below = static_cast<float64>(std::nextafter(static_cast<float32>(maskedDistance), 0.0F));
    CHECK(trace(MakeDownRay(SCENE_QUERY_COVERED_X, 0, 0, below)).Triangle == NO_TRIANGLE);
    CHECK(trace(MakeDownRay(SCENE_QUERY_COVERED_X, 0, maskedDistance, wallDistance)).Triangle == covered.Triangle);
    CHECK(getSource(
              trace(MakeDownRay(SCENE_QUERY_COVERED_X, 0, SCENE_QUERY_PAST_MASK_DISTANCE, wallDistance)).Triangle) ==
          SCENE_QUERY_WALL_SOURCE);
    CHECK(trace(MakeDownRay(SCENE_QUERY_MISS_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH)).Triangle == NO_TRIANGLE);
}

TEST_CASE("Scene query v2 record headers pack every field", "[renderer][scene-query-v2]")
{
    constexpr uint32 SURFACE = 1;
    const uint32 header = testing::MakeSceneHitRecordHeader(SURFACE,
                                                            LUDUS_SCENE_HIT_CODEC_TRIANGLE,
                                                            LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS,
                                                            true,
                                                            LUDUS_SCENE_REPRESENTATION_TRIANGLES);
    CHECK((header & LUDUS_SCENE_HIT_HEADER_REVISION_MASK) == LUDUS_SCENE_HIT_RECORD_REVISION);
    CHECK(((header >> LUDUS_SCENE_HIT_HEADER_RESULT_SHIFT) & LUDUS_SCENE_HIT_HEADER_RESULT_MASK) == SURFACE);
    CHECK(((header >> LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT) & LUDUS_SCENE_HIT_HEADER_CODEC_MASK) ==
          LUDUS_SCENE_HIT_CODEC_TRIANGLE);
    CHECK(((header >> LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT) & LUDUS_SCENE_HIT_HEADER_PAYLOAD_MASK) ==
          LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS);
    CHECK((header & LUDUS_SCENE_HIT_HEADER_FRONT_FACE) != 0);
    CHECK(((header >> LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT) & LUDUS_SCENE_HIT_HEADER_VIEW_MASK) ==
          LUDUS_SCENE_REPRESENTATION_TRIANGLES);
    CHECK((header & LUDUS_SCENE_HIT_HEADER_RESERVED_BITS) == 0);
}
