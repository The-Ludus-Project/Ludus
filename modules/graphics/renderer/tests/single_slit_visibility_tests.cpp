// CPU oracle checks for the single-slit visibility and UTD edge-leg regression (issue 3943).
// Verifies the shipped tests/scenes/diffraction/single-slit.luscene.json geometry, both knife-edge
// EdgeHit records, independent occlusion of every leg, nonzero diffracted power in geometric shadow,
// and relative phase invariants without requiring a GPU device.

#include "single_slit_cases.luslh"
#include "single_slit_visibility_scene.h"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
namespace internal = ludus::graphics::renderer::internal;
namespace testing = ludus::graphics::renderer::testing;
using namespace ludus::foundation;

constexpr internal::EdgeHitGeneration SINGLE_SLIT_GENERATION{{11, 7}};
} // namespace

TEST_CASE("Single-slit CPU oracle matches geometric legs, independent occlusions and shadow diffraction",
          "[renderer][wave-utd][single-slit]")
{
    const testing::SingleSlitScene unoccluded{testing::SingleSlitOcclusion::None};
    const core::UniquePtr<internal::ReferenceJob> job = unoccluded.BuildReferenceScene();

    // Lit center point and shadow point at y = -0.00625 m (row 32 of the 96x64 visibility buffer).
    const testing::SingleSlitOracleResult lit = testing::EvaluateSingleSlitOracle(job->Scene,
                                                                                  SINGLE_SLIT_GENERATION,
                                                                                  unoccluded.LightPositionWorld,
                                                                                  {0.0F, -0.00625F, -1.0F});
    REQUIRE(lit.HasFailed == false);
    CHECK(lit.LeftMakeStatus == internal::EdgeHitStatus::Ready);
    CHECK(lit.RightMakeStatus == internal::EdgeHitStatus::Ready);
    CHECK(lit.DirectQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(lit.LeftIncidentQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(lit.LeftSensorQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(lit.RightIncidentQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(lit.RightSensorQuery == SINGLE_SLIT_QUERY_MISS);

    const testing::SingleSlitOracleResult shadow = testing::EvaluateSingleSlitOracle(job->Scene,
                                                                                     SINGLE_SLIT_GENERATION,
                                                                                     unoccluded.LightPositionWorld,
                                                                                     {0.09375F, -0.00625F, -1.0F});
    REQUIRE(shadow.HasFailed == false);
    CHECK(shadow.DirectQuery == SINGLE_SLIT_QUERY_SURFACE);
    CHECK(shadow.LeftIncidentQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(shadow.LeftSensorQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(shadow.RightIncidentQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(shadow.RightSensorQuery == SINGLE_SLIT_QUERY_MISS);
    CHECK(shadow.TotalPower >= SINGLE_SLIT_SHADOW_MIN_POWER);

    // Independently occlude each of the five legs and verify only that leg flips.
    struct OcclusionCase final
    {
        testing::SingleSlitOcclusion Occlusion;
        bool IsDirectClear;
        bool IsLeftIncidentClear;
        bool IsLeftSensorClear;
        bool IsRightIncidentClear;
        bool IsRightSensorClear;
    };
    constexpr StaticArray<OcclusionCase, 5> CASES{{
        {testing::SingleSlitOcclusion::DirectOnly, false, true, true, true, true},
        {testing::SingleSlitOcclusion::LeftIncident, true, false, true, true, true},
        {testing::SingleSlitOcclusion::LeftSensor, true, true, false, true, true},
        {testing::SingleSlitOcclusion::RightIncident, true, true, true, false, true},
        {testing::SingleSlitOcclusion::RightSensor, true, true, true, true, false},
    }};
    for (const OcclusionCase& testCase : CASES)
    {
        CAPTURE(testing::GetSingleSlitOcclusionName(testCase.Occlusion));
        const testing::SingleSlitScene occluded{testCase.Occlusion};
        const core::UniquePtr<internal::ReferenceJob> occludedJob = occluded.BuildReferenceScene();
        const testing::SingleSlitOracleResult result = testing::EvaluateSingleSlitOracle(occludedJob->Scene,
                                                                                         SINGLE_SLIT_GENERATION,
                                                                                         occluded.LightPositionWorld,
                                                                                         {0.00625F, -0.00625F, -1.0F});
        REQUIRE(result.HasFailed == false);
        CHECK((result.DirectQuery == SINGLE_SLIT_QUERY_MISS) == testCase.IsDirectClear);
        CHECK((result.LeftIncidentQuery == SINGLE_SLIT_QUERY_MISS) == testCase.IsLeftIncidentClear);
        CHECK((result.LeftSensorQuery == SINGLE_SLIT_QUERY_MISS) == testCase.IsLeftSensorClear);
        CHECK((result.RightIncidentQuery == SINGLE_SLIT_QUERY_MISS) == testCase.IsRightIncidentClear);
        CHECK((result.RightSensorQuery == SINGLE_SLIT_QUERY_MISS) == testCase.IsRightSensorClear);
        if (testCase.Occlusion == testing::SingleSlitOcclusion::DirectOnly)
        {
            CHECK(result.TotalPower > 0.0);
        }
    }
}
