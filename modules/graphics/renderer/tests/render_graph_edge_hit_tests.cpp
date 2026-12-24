// Checked edge construction on Metal and Vulkan, once per traversal strategy; MakeEdgeHit reads the packed hierarchy
// under each. edge_hit_parity.h owns the comparison, and render_graph_edge_record_tests.cpp runs the structured-record
// configuration that Direct3D 12 and WebGPU also cook.

#include "edge_hit_parity.h"

#include <catch2/catch_test_macros.hpp>

namespace testing = ludus::graphics::renderer::testing;

TEST_CASE("Checked edge construction records match the CPU twin with the compute BVH strategy",
          "[render-graph][gpu][edge-hit][reference-compute]")
{
    testing::CheckEdgeHitParity({ .Directory = LUDUS_RG3_EDGE_HIT_BVH_DIRECTORY, .File = "rg2_edge_hit_bvh.lurgrt" });
}

TEST_CASE("Checked edge construction records match the CPU twin with the native query strategy",
          "[render-graph][gpu][edge-hit][reference-compute]")
{
    testing::CheckEdgeHitParity(
    {
        .Directory = LUDUS_RG3_EDGE_HIT_NATIVE_DIRECTORY,
        .File = "rg2_edge_hit_native.lurgrt",
        .IsNative = true,
    });
}
