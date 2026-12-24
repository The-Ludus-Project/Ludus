// Edge visibility on Metal and Vulkan, once per traversal strategy. edge_visibility_parity.h owns the comparison, and
// render_graph_edge_record_tests.cpp runs the structured-record configurations that Direct3D 12 and WebGPU also cook.

#include "edge_visibility_parity.h"

#include <catch2/catch_test_macros.hpp>

namespace testing = ludus::graphics::renderer::testing;

TEST_CASE("Edge visibility records match the CPU answers with the compute BVH strategy",
          "[render-graph][gpu][edge-visibility][reference-compute]")
{
    testing::CheckEdgeVisibilityParity(
    {
        .Directory = LUDUS_RG3_EDGE_VISIBILITY_BVH_DIRECTORY,
        .File = "rg2_edge_visibility_bvh.lurgrt",
    });
}

TEST_CASE("Edge visibility records match the CPU answers with the triangle loop strategy",
          "[render-graph][gpu][edge-visibility][reference-compute]")
{
    testing::CheckEdgeVisibilityParity(
    {
        .Directory = LUDUS_RG3_EDGE_VISIBILITY_LOOP_DIRECTORY,
        .File = "rg2_edge_visibility_loop.lurgrt",
    });
}

TEST_CASE("Edge visibility records match the CPU answers with the native query strategy",
          "[render-graph][gpu][edge-visibility][reference-compute]")
{
    testing::CheckEdgeVisibilityParity(
    {
        .Directory = LUDUS_RG3_EDGE_VISIBILITY_NATIVE_DIRECTORY,
        .File = "rg2_edge_visibility_native.lurgrt",
        .IsNative = true,
    });
}
