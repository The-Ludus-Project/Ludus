// The edge fixtures' structured-record configurations (issue 3960). WebGPU and Direct3D 12 cook scene compute only for
// an ordered native structured Buffer, so these cases run on every compute backend: with the ray suite on Metal and
// Vulkan, with the Direct3D 12 suite, and in a browser through tools/web-edge-parity-probe.

#include "edge_hit_parity.h"
#include "edge_visibility_parity.h"

#include <catch2/catch_test_macros.hpp>

namespace testing = ludus::graphics::renderer::testing;

TEST_CASE("Checked edge construction structured records match the CPU twin",
          "[render-graph][gpu][edge-hit][edge-records][reference-compute]")
{
    testing::CheckEdgeHitParity(
    {
        .Directory = LUDUS_RG3_EDGE_HIT_RECORDS_DIRECTORY,
        .File = "rg2_edge_hit_records.lurgrt",
    });
}

TEST_CASE("Edge visibility structured records match the CPU answers with the compute BVH strategy",
          "[render-graph][gpu][edge-visibility][edge-records][reference-compute]")
{
    testing::CheckEdgeVisibilityParity(
    {
        .Directory = LUDUS_RG3_EDGE_VISIBILITY_RECORDS_DIRECTORY,
        .File = "rg2_edge_visibility_records.lurgrt",
    });
}

TEST_CASE("Edge visibility structured records match the CPU answers with the triangle loop strategy",
          "[render-graph][gpu][edge-visibility][edge-records][reference-compute]")
{
    testing::CheckEdgeVisibilityParity(
    {
        .Directory = LUDUS_RG3_EDGE_VISIBILITY_RECORDSLOOP_DIRECTORY,
        .File = "rg2_edge_visibility_recordsloop.lurgrt",
    });
}
