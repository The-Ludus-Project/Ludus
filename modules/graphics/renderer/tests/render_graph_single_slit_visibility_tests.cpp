// Single-slit visibility fix and UTD edge-leg parity across ComputeBvh, TriangleLoop, and NativeQuery
// traversals (issue 3943).

#include "single_slit_visibility_parity.h"

#include <catch2/catch_test_macros.hpp>

namespace testing = ludus::graphics::renderer::testing;

TEST_CASE("Single-slit visibility fix and UTD legs match CPU oracle with the compute BVH strategy",
          "[render-graph][gpu][single-slit][edge-visibility][reference-compute]")
{
    testing::CheckSingleSlitVisibilityParity(
        {
            .Directory = LUDUS_RG3_SINGLE_SLIT_VISIBILITY_BVH_DIRECTORY,
            .File = "rg2_single_slit_visibility_bvh.lurgrt",
        },
        "Bvh");
}

TEST_CASE("Single-slit visibility fix and UTD legs match CPU oracle with the triangle loop strategy",
          "[render-graph][gpu][single-slit][edge-visibility][reference-compute]")
{
    testing::CheckSingleSlitVisibilityParity(
        {
            .Directory = LUDUS_RG3_SINGLE_SLIT_VISIBILITY_LOOP_DIRECTORY,
            .File = "rg2_single_slit_visibility_loop.lurgrt",
        },
        "Loop");
}

TEST_CASE("Single-slit visibility fix and UTD legs match CPU oracle with the native query strategy",
          "[render-graph][gpu][single-slit][edge-visibility][reference-compute]")
{
    testing::CheckSingleSlitVisibilityParity(
        {
            .Directory = LUDUS_RG3_SINGLE_SLIT_VISIBILITY_NATIVE_DIRECTORY,
            .File = "rg2_single_slit_visibility_native.lurgrt",
            .IsNative = true,
        },
        "Native");
}
