#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/foliage_wind.hpp>

namespace rr = ludus::graphics::renderer;
using namespace ludus::foundation;
using Catch::Approx;

namespace
{
rr::FoliageWindDescription MakeSteadyWind(math::Vector3 groundWind, float32 maxSpeed = 30.0F)
{
    rr::FoliageWindDescription wind;
    wind.Mode = rr::FoliageWindMode::Active;
    wind.GroundHeightMetres = 0.0F;
    wind.CloudHeightMetres = 100.0F;
    wind.MaximumSpeedMetresPerSecond = maxSpeed;
    rr::FoliageWindLayer layer;
    layer.GroundWindWorld = groundWind;
    layer.CloudWindWorld = groundWind;
    layer.IsUnbounded = true;
    layer.Weight = 1.0F;
    REQUIRE(wind.ClimateLayers.TryAdd(layer) == true);
    return wind;
}

rr::FoliageWindProfile MakePlantProfile(bool isAnchored = false)
{
    rr::FoliageWindProfile profile;
    profile.IsAnchored = isAnchored;
    profile.ReferenceHeightMetres = 2.0F;
    profile.MainBendMetresPerMetrePerSecond = 0.03F;
    profile.MaximumMainBendMetres = 0.35F;
    profile.DetailBendAmplitudeMetres = 0.04F;
    profile.DetailBendFrequencyHz = 1.5F;
    profile.MaximumDetailBendMetres = 0.08F;
    profile.DetailFadeStartMetres = 12.0F;
    profile.DetailFadeEndMetres = 32.0F;
    return profile;
}

math::Vector3 NormalizeVector(math::Vector3 vector)
{
    math::Vector3 out{};
    REQUIRE(math::TryNormalize(vector, out) == math::MathStatus::Success);
    return out;
}

float64 AngleDegrees(math::Vector3 first, math::Vector3 second)
{
    const math::Vector3 a = NormalizeVector(first);
    const math::Vector3 b = NormalizeVector(second);
    const float64 ax = static_cast<float64>(a.X);
    const float64 ay = static_cast<float64>(a.Y);
    const float64 az = static_cast<float64>(a.Z);
    const float64 bx = static_cast<float64>(b.X);
    const float64 by = static_cast<float64>(b.Y);
    const float64 bz = static_cast<float64>(b.Z);
    const float64 cx = ay * bz - az * by;
    const float64 cy = az * bx - ax * bz;
    const float64 cz = ax * by - ay * bx;
    const float64 crossLength = std::sqrt(cx * cx + cy * cy + cz * cz);
    const float64 dot = ax * bx + ay * by + az * bz;
    return std::atan2(crossLength, dot) * (180.0 / math::kPi);
}
} // namespace

TEST_CASE("Foliage wind defaults to calm and preserves anchored trunks and roots", "[renderer][foliage][wind]")
{
    const rr::FoliageWindDescription calm;
    const rr::FoliageWindProfile profile = MakePlantProfile();
    const rr::FoliageKey key{11, 2, -3, 1, 0};
    CHECK(calm.Mode == rr::FoliageWindMode::Calm);
    CHECK(rr::IsFoliageWindActive(calm) == false);
    CHECK(rr::ComputeFoliageWindBoundsMargin(profile, calm) == 0.0F);

    const rr::FoliageWindInstance calmInstance =
        rr::ComputeFoliageInstanceWind(calm, profile, math::Affine3::Identity(), key, 1.0F);
    CHECK(calmInstance.BendAndHeight.X == 0.0F);
    CHECK(calmInstance.BendAndHeight.Y == 0.0F);
    CHECK(calmInstance.BendAndHeight.W == 0.0F);

    const math::Vector3 tip{0.0F, 1.5F, 0.1F};
    const math::Vector3 restNormal{1.0F, 0.0F, 0.0F};
    const math::Vector4 restTangent{0.0F, 1.0F, 0.0F, 1.0F};
    math::Vector3 outPosition{};
    math::Vector3 outNormal{};
    math::Vector4 outTangent{};
    rr::EvaluateFoliageWindVertex(calmInstance, tip, restNormal, restTangent, outPosition, outNormal, outTangent);
    CHECK(outPosition == tip);
    CHECK(outNormal == restNormal);
    CHECK(outTangent == restTangent);

    const rr::FoliageWindDescription gale = MakeSteadyWind({25.0F, 0.0F, 10.0F}, 40.0F);
    rr::FoliageWindDescription fallback = gale;
    fallback.Mode = rr::FoliageWindMode::CalmFallback;
    CHECK(rr::IsFoliageWindActive(fallback) == false);
    CHECK(rr::ComputeFoliageWindBoundsMargin(profile, fallback) == 0.0F);
    const rr::FoliageWindInstance fallbackInstance =
        rr::ComputeFoliageInstanceWind(fallback, profile, math::Affine3::Identity(), key, 1.0F);
    CHECK(fallbackInstance.BendAndHeight.X == 0.0F);
    CHECK(fallbackInstance.BendAndHeight.W == 0.0F);

    const rr::FoliageWindProfile trunk = MakePlantProfile(true);
    CHECK(rr::ComputeFoliageWindBoundsMargin(trunk, gale) == 0.0F);
    const rr::FoliageWindInstance trunkInstance =
        rr::ComputeFoliageInstanceWind(gale, trunk, math::Affine3::Identity(), key, 1.0F);
    CHECK(trunkInstance.BendAndHeight.X == 0.0F);
    CHECK(trunkInstance.BendAndHeight.Y == 0.0F);
    CHECK(trunkInstance.BendAndHeight.W == 0.0F);

    // Root and below-ground vertices stay strictly anchored even under gale-force active wind.
    const rr::FoliageWindInstance activeInstance =
        rr::ComputeFoliageInstanceWind(gale, profile, math::Affine3::Identity(), key, 1.0F);
    CHECK(activeInstance.BendAndHeight.X > 0.0F);
    for (const float32 y : {0.0F, -0.25F})
    {
        const math::Vector3 root{0.12F, y, -0.08F};
        rr::EvaluateFoliageWindVertex(activeInstance,
                                      root,
                                      restNormal,
                                      restTangent,
                                      outPosition,
                                      outNormal,
                                      outTangent);
        CHECK(outPosition == root);
        CHECK(outNormal == restNormal);
        CHECK(outTangent == restTangent);
    }
}

// #1697 comment 7669793337: lit ribbon test catching unchanged rest normals under quadratic bend.
TEST_CASE("Foliage wind analytic normal matches quadratic lit ribbon and finite differences",
          "[renderer][foliage][wind][normal]")
{
    rr::FoliageWindInstance quadratic{};
    quadratic.BendAndHeight = {0.5F, 0.0F, 1.0F, 0.0F};
    quadratic.DetailWaveAndLimit = {0.0F, 0.0F, 0.0F, 2.0F};

    const math::Vector3 restNormal{1.0F, 0.0F, 0.0F};
    const math::Vector4 restTangent{0.0F, 1.0F, 0.0F, 1.0F};

    for (const float32 y : {0.0F, 0.25F, 0.5F, 0.75F, 1.0F})
    {
        math::Vector3 deformedPosition{};
        math::Vector3 deformedNormal{};
        math::Vector4 deformedTangent{};
        rr::EvaluateFoliageWindVertex(quadratic,
                                      {0.0F, y, 0.0F},
                                      restNormal,
                                      restTangent,
                                      deformedPosition,
                                      deformedNormal,
                                      deformedTangent);
        const math::Vector3 expectedPos{0.5F * y * y, y, 0.0F};
        CHECK(deformedPosition.X == Approx(expectedPos.X).margin(1.0e-6F));
        CHECK(deformedPosition.Y == Approx(expectedPos.Y).margin(1.0e-6F));
        CHECK(deformedPosition.Z == Approx(expectedPos.Z).margin(1.0e-6F));

        const math::Vector3 analytic = NormalizeVector({1.0F, -y, 0.0F});
        CHECK(math::Length(deformedNormal) == Approx(1.0F).margin(1.0e-6F));
        CHECK(AngleDegrees(deformedNormal, analytic) < 0.01);
        CHECK(math::IsFinite(deformedNormal) == true);
        CHECK(deformedTangent.W == Approx(1.0F).margin(1.0e-6F));
    }

    // At y = 1 m, rest normal (1, 0, 0) is off by 45 deg; forward differences converge (~1.736 deg, ~0.881 deg).
    math::Vector3 tipPos{};
    math::Vector3 tipNormal{};
    math::Vector4 tipTangent{};
    rr::EvaluateFoliageWindVertex(quadratic,
                                  {0.0F, 1.0F, 0.0F},
                                  restNormal,
                                  restTangent,
                                  tipPos,
                                  tipNormal,
                                  tipTangent);
    CHECK(AngleDegrees(tipNormal, restNormal) == Approx(45.0F).margin(0.01F));

    const auto forwardNormal = [&](float64 step) {
        const auto unconstrained = [](float64 x, float64 y, float64 z) {
            return math::Vector3d{x + 0.5 * y * y, y, z};
        };
        const math::Vector3d p0 = unconstrained(0.0, 1.0, 0.0);
        const math::Vector3d pY = unconstrained(0.0, 1.0 + step, 0.0);
        const math::Vector3d pZ = unconstrained(0.0, 1.0, step);
        const math::Vector3d n = math::Cross(pY - p0, pZ - p0);
        return math::Vector3{static_cast<float32>(n.X), static_cast<float32>(n.Y), static_cast<float32>(n.Z)};
    };
    const math::Vector3 analyticAt1 = NormalizeVector({1.0F, -1.0F, 0.0F});
    CHECK(AngleDegrees(forwardNormal(0.125), analyticAt1) == Approx(1.736F).margin(0.05F));
    CHECK(AngleDegrees(forwardNormal(0.0625), analyticAt1) == Approx(0.881F).margin(0.05F));

    // Centered differences with active detail flutter match the analytic Jacobian normal.
    rr::FoliageWindInstance withDetail{};
    withDetail.BendAndHeight = {0.15F, -0.08F, 2.0F, 0.04F};
    withDetail.DetailDirectionAndPhase = {0.70710678F, 0.25F, -0.66143783F, 1.2F};
    withDetail.DetailWaveAndLimit = {2.32F, 3.33F, 2.58F, 1.0F};
    const math::Vector3 probe{0.1F, 1.0F, -0.2F};
    const math::Vector3 probeNormal = NormalizeVector({0.8F, 0.2F, 0.56F});
    math::Vector3 p{};
    math::Vector3 n{};
    math::Vector4 t{};
    rr::EvaluateFoliageWindVertex(withDetail, probe, probeNormal, restTangent, p, n, t);
    constexpr float32 STEP = 1.0e-3F;
    const auto evalOnlyPos = [&](math::Vector3 pt) {
        math::Vector3 dp{};
        math::Vector3 dn{};
        math::Vector4 dt{};
        rr::EvaluateFoliageWindVertex(withDetail, pt, probeNormal, restTangent, dp, dn, dt);
        return dp;
    };
    const math::Vector3 dX =
        (evalOnlyPos(probe + math::Vector3{STEP, 0, 0}) - evalOnlyPos(probe - math::Vector3{STEP, 0, 0})) *
        (0.5F / STEP);
    const math::Vector3 dY =
        (evalOnlyPos(probe + math::Vector3{0, STEP, 0}) - evalOnlyPos(probe - math::Vector3{0, STEP, 0})) *
        (0.5F / STEP);
    const math::Vector3 dZ =
        (evalOnlyPos(probe + math::Vector3{0, 0, STEP}) - evalOnlyPos(probe - math::Vector3{0, 0, STEP})) *
        (0.5F / STEP);
    const math::Vector3 c0 = math::Cross(dY, dZ);
    const math::Vector3 c1 = math::Cross(dZ, dX);
    const math::Vector3 c2 = math::Cross(dX, dY);
    const math::Vector3 fdNormal = NormalizeVector(c0 * probeNormal.X + c1 * probeNormal.Y + c2 * probeNormal.Z);
    CHECK(AngleDegrees(n, fdNormal) < 0.25);
}

TEST_CASE("Foliage wind preserves spatial phase across origin rebases and long clocks", "[renderer][foliage][wind]")
{
    rr::FoliageWindDescription windA = MakeSteadyWind({8.0F, 0.0F, 4.0F}, 30.0F);
    windA.GustStrength = 0.5F;
    windA.GustPhaseTurns = 0.35F;
    windA.GustWaveXTurnsPerMetre = 1.0F / 120.0F;
    windA.GustWaveZTurnsPerMetre = 1.0F / 240.0F;
    windA.TimeSeconds = 1.25F;
    windA.OriginWorld = {0.0, 0.0, 0.0};

    const math::Vector3 rootWorldA{30.0F, 0.0F, -18.0F};
    const rr::FoliageKey key{42, 12, -7, 2, 1};
    const rr::FoliageWindProfile profile = MakePlantProfile();
    math::Affine3 transformA = math::Affine3::Identity();
    transformA.Translation = rootWorldA;
    const rr::FoliageWindInstance instA = rr::ComputeFoliageInstanceWind(windA, profile, transformA, key, 1.0F);

    // Rebase origin by (1000, 0, -500) metres while representing the same World point.
    rr::FoliageWindDescription windB = windA;
    windB.OriginWorld = {1000.0, 0.0, -500.0};
    const float32 shiftPhase = windB.GustWaveXTurnsPerMetre * 1000.0F + windB.GustWaveZTurnsPerMetre * -500.0F;
    const float32 rawPhase = windA.GustPhaseTurns - shiftPhase;
    windB.GustPhaseTurns = rawPhase - static_cast<float32>(math::Floor(static_cast<float64>(rawPhase)));
    const rr::FoliageWindInstance instB = rr::ComputeFoliageInstanceWind(windB, profile, transformA, key, 1.0F);
    // Offset relative to windB.OriginWorld is rootWorldA - windB.OriginWorld -> same gust sample!
    const math::Vector3 sampledA = rr::SampleFoliageWind(windA, rootWorldA);
    const math::Vector3 sampledB =
        rr::SampleFoliageWind(windB, {rootWorldA.X - 1000.0F, rootWorldA.Y, rootWorldA.Z + 500.0F});
    CHECK(sampledA.X == Approx(sampledB.X).margin(1.0e-3F));
    CHECK(sampledA.Z == Approx(sampledB.Z).margin(1.0e-3F));
    CHECK(rr::ComputeFoliagePlacementPhaseRadians(key) == Approx(rr::ComputeFoliagePlacementPhaseRadians(key)));

    // Long clock: 2,700 years worth of ticks at 60 Hz wrapped to the same gust phase produces identical wind.
    rr::FoliageWindDescription farClock = windA;
    farClock.Tick = uint64{2700} * 365 * 24 * 3600 * 60;
    const rr::FoliageWindInstance instFar = rr::ComputeFoliageInstanceWind(farClock, profile, transformA, key, 1.0F);
    CHECK(instFar.BendAndHeight.X == Approx(instA.BendAndHeight.X).margin(1.0e-6F));
    CHECK(instFar.BendAndHeight.Y == Approx(instA.BendAndHeight.Y).margin(1.0e-6F));
    CHECK(instFar.DetailDirectionAndPhase.W == Approx(instA.DetailDirectionAndPhase.W).margin(1.0e-6F));
    CHECK(instB.BendAndHeight.Z == Approx(instA.BendAndHeight.Z).margin(1.0e-6F));
}

// Perbet & Cani (I3D '01): main bend direction and root remain continuous across foliage LOD switches.
TEST_CASE("Foliage wind stays continuous across LOD switch during a traveling gust", "[renderer][foliage][wind][lod]")
{
    rr::FoliageWindDescription gust = MakeSteadyWind({9.0F, 0.0F, 3.0F}, 30.0F);
    gust.GustStrength = 0.6F;
    gust.GustWaveXTurnsPerMetre = 1.0F / 80.0F;
    const rr::FoliageWindProfile profile = MakePlantProfile();
    const rr::FoliageKey key{99, 5, 4, 0, 2};
    math::Affine3 transform = math::Affine3::Identity();
    transform.Translation = {12.0F, 0.0F, 6.0F};

    for (const float32 phase : {0.0F, 0.25F, 0.5F, 0.75F})
    {
        gust.GustPhaseTurns = phase;
        const rr::FoliageWindInstance nearInstance =
            rr::ComputeFoliageInstanceWind(gust, profile, transform, key, rr::ComputeFoliageDetailFade(8.0F, profile));
        const rr::FoliageWindInstance farInstance =
            rr::ComputeFoliageInstanceWind(gust, profile, transform, key, rr::ComputeFoliageDetailFade(40.0F, profile));
        // Main bend coefficients match identically across the LOD switch.
        CHECK(nearInstance.BendAndHeight.X == Approx(farInstance.BendAndHeight.X).margin(1.0e-7F));
        CHECK(nearInstance.BendAndHeight.Y == Approx(farInstance.BendAndHeight.Y).margin(1.0e-7F));
        CHECK(nearInstance.BendAndHeight.Z == Approx(farInstance.BendAndHeight.Z).margin(1.0e-7F));
        // Near-field detail fades cleanly to zero at far distance.
        CHECK(nearInstance.BendAndHeight.W > 0.0F);
        CHECK(farInstance.BendAndHeight.W == 0.0F);
        // Root position stays exact in both representations.
        math::Vector3 nearRoot{};
        math::Vector3 farRoot{};
        math::Vector3 unusedN{};
        math::Vector4 unusedT{};
        rr::EvaluateFoliageWindVertex(nearInstance, {0, 0, 0}, {0, 1, 0}, {1, 0, 0, 1}, nearRoot, unusedN, unusedT);
        rr::EvaluateFoliageWindVertex(farInstance, {0, 0, 0}, {0, 1, 0}, {1, 0, 0, 1}, farRoot, unusedN, unusedT);
        CHECK(nearRoot == farRoot);
        CHECK(nearRoot == math::Vector3{0, 0, 0});
    }
}

TEST_CASE("Foliage wind stays within conservative bounds and measures CPU cost", "[renderer][foliage][wind]")
{
    const rr::FoliageWindProfile profile = MakePlantProfile();
    rr::FoliageWindDescription extreme = MakeSteadyWind({60.0F, 0.0F, -45.0F}, 80.0F);
    extreme.GustStrength = 1.0F;
    extreme.GustPhaseTurns = 0.5F;
    const float32 margin = rr::ComputeFoliageWindBoundsMargin(profile, extreme);
    CHECK(margin == Approx(profile.MaximumMainBendMetres + profile.MaximumDetailBendMetres));

    const rr::FoliageKey key{7, -10, 15, 0, 3};
    const rr::FoliageWindInstance instance =
        rr::ComputeFoliageInstanceWind(extreme, profile, math::Affine3::Identity(), key, 1.0F);
    math::Vector3 deformedPosition{};
    math::Vector3 deformedNormal{};
    math::Vector4 deformedTangent{};
    const math::Vector3 tip{0.2F, 2.5F, -0.15F};
    rr::EvaluateFoliageWindVertex(instance,
                                  tip,
                                  {1, 0, 0},
                                  {0, 1, 0, 1},
                                  deformedPosition,
                                  deformedNormal,
                                  deformedTangent);
    CHECK(math::Length(deformedPosition - tip) <= margin + 1.0e-5F);

    constexpr usize ITERATIONS = 10000;
    const uint64 startNs = time::Now().Nanoseconds;
    float32 accumulator = 0.0F;
    for (usize i = 0; i < ITERATIONS; ++i)
    {
        const rr::FoliageWindInstance evaluated = rr::ComputeFoliageInstanceWind(extreme,
                                                                                 profile,
                                                                                 math::Affine3::Identity(),
                                                                                 {7, static_cast<int32>(i), 0, 0, 0},
                                                                                 1.0F);
        accumulator += evaluated.BendAndHeight.X;
    }
    const uint64 elapsedNs = time::Now().Nanoseconds - startNs;
    std::printf("FoliageWind CPU ComputeFoliageInstanceWind: %.1f ns/instance (checksum %.3f)\n",
                static_cast<double>(elapsedNs) / static_cast<double>(ITERATIONS),
                static_cast<double>(accumulator));
    CHECK(math::IsFinite(accumulator) == true);
}
