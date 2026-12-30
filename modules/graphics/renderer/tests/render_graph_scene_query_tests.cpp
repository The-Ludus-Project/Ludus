// Scene query interface v2 (scene_query.slang, issue 3682): raw GPU records of the scene_query_v2 fixture against the
// independent float64 full-scan oracle (scene_query_oracle.h) on masked holes, coincident instances, exact ties,
// closed intervals, misses, self-intersections, exclusions and visibility, plus the per-query budget charge and every
// hit record rejection. The fixture runs once per traversal strategy; the v2 triangle provider ignores the strategy.

#include "scene_query_case_checks.h"
#include "scene_query_cases.h"
#include "scene_query_scene.h"
#include "work_item_records.h"

#include <ludus/foundation/containers/array.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace testing = ludus::graphics::renderer::testing;

namespace
{
void CheckSceneQueryParity(const testing::WorkItemPackage& location, bool isNative, bool hasPackedTieOrder)
{
    const testing::SceneQueryScene source;
    const testing::WorkItemScene scene
    {
        .Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()},
        .Items = {source.Items.GetData(), source.Items.GetSize()},
        .InputsOrNull = &source.Inputs,
        .SourceRevision = testing::SCENE_QUERY_CASE_REVISION,
    };
    const Array<testing::CaseRecord> records =
        testing::RunWorkItems<testing::CaseRecord>(location, isNative, scene, SCENE_QUERY_CASE_COUNT);

    testing::CheckSceneQueryCases(records, source, hasPackedTieOrder);
}
} // namespace

TEST_CASE("Scene query v2 records match the CPU oracle with the compute BVH strategy",
          "[render-graph][gpu][scene-query-v2][reference-compute]")
{
    CheckSceneQueryParity({LUDUS_RG3_SCENE_QUERY_V2_BVH_DIRECTORY, "rg2_scene_query_v2_bvh.lurgrt"}, false, true);
}

TEST_CASE("Scene query v2 records match the CPU oracle with the triangle loop strategy",
          "[render-graph][gpu][scene-query-v2][reference-compute]")
{
    CheckSceneQueryParity({LUDUS_RG3_SCENE_QUERY_V2_LOOP_DIRECTORY, "rg2_scene_query_v2_loop.lurgrt"}, false, true);
}

TEST_CASE("Scene query v2 records match the CPU oracle with the native query strategy",
          "[render-graph][gpu][scene-query-v2][reference-compute]")
{
    CheckSceneQueryParity({LUDUS_RG3_SCENE_QUERY_V2_NATIVE_DIRECTORY, "rg2_scene_query_v2_native.lurgrt"}, true, false);
}
