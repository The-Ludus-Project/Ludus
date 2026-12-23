#include "../src/internal/reference_subsurface.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

// The production finite-slab fit against the deterministic comparator of scripts/python/skin_slab_fit.py, without a
// scene. The paired CPU and GPU captures of a slab are in reference_compute_tests.cpp.
namespace
{
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
using namespace ludus::foundation;

/// 1 - F0 of the diffuse exit, and the paired slab fixture's 0.006 radiance at 3 W/m^2 as a radiance factor.
constexpr float64 NORMAL_TRANSMISSION = .96;
constexpr float64 SLAB_FACTOR_TOLERANCE = .0063;
constexpr float32 OPTICAL_DEPTH_SCALE = LUDUS_REFERENCE_SUBSURFACE_SLAB_OPTICAL_DEPTH_SCALE;

/// One cell of docs/assets/renderer/reference-skin-slab-sweep.json: axial radiance factors pi L / E of the
/// index-matched isotropic slab whose half-space matches BaseColour.
struct SlabCell final
{
    float32 BaseColour;
    float32 OpticalDepth;
    float64 Reflected;
    float64 Transmitted;
};
// Single-scattering albedos 0.1, 0.3, 0.5, 0.7, 0.8, 0.9, 0.95, 0.98 and 0.99.
constexpr SlabCell SLAB_CELLS[]{
    {0.013997F, 1, 0.011477, 0.009817},  {0.013997F, 3, 0.013399, 0.004136},  {0.013997F, 10, 0.013437, 0.000013},
    {0.013997F, 20, 0.013437, 0.000000}, {0.013997F, 32, 0.013437, 0.000000}, {0.049601F, 1, 0.039332, 0.034033},
    {0.049601F, 3, 0.047419, 0.015768},  {0.049601F, 10, 0.047617, 0.000058}, {0.049601F, 20, 0.047617, 0.000000},
    {0.049601F, 32, 0.047617, 0.000000}, {0.10193F, 1, 0.076577, 0.067137},   {0.10193F, 3, 0.097164, 0.035729},
    {0.10193F, 10, 0.097853, 0.000174},  {0.10193F, 20, 0.097853, 0.000000},  {0.10193F, 32, 0.097853, 0.000000},
    {0.190248F, 1, 0.129233, 0.115032},  {0.190248F, 3, 0.179742, 0.076360},  {0.190248F, 10, 0.182637, 0.000661},
    {0.190248F, 20, 0.182637, 0.000000}, {0.190248F, 32, 0.182637, 0.000000}, {0.266074F, 1, 0.164824, 0.147964},
    {0.266074F, 3, 0.248046, 0.116344},  {0.266074F, 10, 0.255429, 0.001777}, {0.266074F, 20, 0.255429, 0.000002},
    {0.266074F, 32, 0.255429, 0.000000}, {0.401117F, 1, 0.209999, 0.190263},  {0.401117F, 3, 0.358860, 0.191174},
    {0.401117F, 10, 0.385051, 0.007994}, {0.401117F, 20, 0.385069, 0.000043}, {0.401117F, 32, 0.385067, 0.000000},
    {0.533688F, 1, 0.237519, 0.216254},  {0.533688F, 3, 0.447561, 0.257909},  {0.533688F, 10, 0.512006, 0.025569},
    {0.533688F, 20, 0.512334, 0.000579}, {0.533688F, 32, 0.512330, 0.000006}, {0.690249F, 1, 0.256052, 0.233839},
    {0.690249F, 3, 0.521398, 0.316925},  {0.690249F, 10, 0.658302, 0.069662}, {0.690249F, 20, 0.662591, 0.006125},
    {0.690249F, 32, 0.662616, 0.000332}, {0.788224F, 1, 0.262614, 0.240081},  {0.788224F, 3, 0.551174, 0.341447},
    {0.788224F, 10, 0.741634, 0.107969}, {0.788224F, 20, 0.756202, 0.018901}, {0.788224F, 32, 0.756649, 0.002382},
};
} // namespace

TEST_CASE("Reference skin slab fractions match the plane-parallel comparator across albedo and depth",
          "[renderer][skin]")
{
    for (const SlabCell& cell : SLAB_CELLS)
    {
        const internal::ReferenceSubsurfaceSlabFractions fractions =
            internal::EvaluateReferenceSubsurfaceSlab(cell.BaseColour, cell.OpticalDepth / OPTICAL_DEPTH_SCALE);
        const float64 scale = NORMAL_TRANSMISSION * static_cast<float64>(cell.BaseColour);
        const float64 reflectedError = scale * static_cast<float64>(fractions.Reflected) - cell.Reflected;
        const float64 transmittedError = scale * static_cast<float64>(fractions.Transmitted) - cell.Transmitted;
        CAPTURE(cell.BaseColour, cell.OpticalDepth, reflectedError, transmittedError);
        CHECK(math::Abs(reflectedError) <= SLAB_FACTOR_TOLERANCE);
        CHECK(math::Abs(transmittedError) <= SLAB_FACTOR_TOLERANCE);
    }
}

TEST_CASE("Reference skin slabs reflect monotonically toward their half-space and never create light",
          "[renderer][skin]")
{
    constexpr uint32 COLOUR_STEPS = 100;
    constexpr uint32 THICKNESS_STEPS = 400;
    constexpr float32 THICKNESS_RANGE = 1.25F * LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE;
    // Binary32 rounding of the fractions, which are at most about two.
    constexpr float32 ROUNDING = 1e-5F;
    // Largest change of either fraction over one thickness step of 0.2 in optical depth.
    constexpr float32 LARGEST_STEP = .35F;
    for (uint32 colourStep = 0; colourStep <= COLOUR_STEPS; ++colourStep)
    {
        const float32 baseColour = static_cast<float32>(colourStep) / COLOUR_STEPS;
        internal::ReferenceSubsurfaceSlabFractions previous{ .Reflected = 0, .Transmitted = 0 };
        for (uint32 step = 1; step <= THICKNESS_STEPS; ++step)
        {
            const float32 thickness = THICKNESS_RANGE * static_cast<float32>(step) / THICKNESS_STEPS;
            const internal::ReferenceSubsurfaceSlabFractions fractions =
                internal::EvaluateReferenceSubsurfaceSlab(baseColour, thickness);
            CAPTURE(baseColour, thickness, fractions.Reflected, fractions.Transmitted);
            REQUIRE(math::IsFinite(fractions.Reflected) == true);
            REQUIRE(math::IsFinite(fractions.Transmitted) == true);
            REQUIRE(fractions.Reflected >= previous.Reflected - ROUNDING);
            REQUIRE(fractions.Reflected <= 1);
            REQUIRE(fractions.Transmitted >= 0);
            REQUIRE(baseColour * (fractions.Reflected + fractions.Transmitted) <= 1 + ROUNDING);
            // The thick blend and the energy bound join the fit without a jump.
            REQUIRE(math::Abs(fractions.Reflected - previous.Reflected) <= LARGEST_STEP);
            REQUIRE(math::Abs(fractions.Transmitted - previous.Transmitted) <= LARGEST_STEP);
            if (thickness >= LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE)
            {
                REQUIRE(fractions.Reflected == 1);
                REQUIRE(fractions.Transmitted == 0);
            }
            previous = fractions;
        }
    }
}

TEST_CASE("Reference skin slab fractions clamp base colours outside the unit range", "[renderer][skin]")
{
    constexpr float32 THICKNESS = .5F;
    const internal::ReferenceSubsurfaceSlabFractions black = internal::EvaluateReferenceSubsurfaceSlab(0, THICKNESS);
    const internal::ReferenceSubsurfaceSlabFractions white = internal::EvaluateReferenceSubsurfaceSlab(1, THICKNESS);
    const internal::ReferenceSubsurfaceSlabFractions below = internal::EvaluateReferenceSubsurfaceSlab(-1, THICKNESS);
    const internal::ReferenceSubsurfaceSlabFractions above = internal::EvaluateReferenceSubsurfaceSlab(2, THICKNESS);
    CHECK(below.Reflected == black.Reflected);
    CHECK(below.Transmitted == black.Transmitted);
    CHECK(above.Reflected == white.Reflected);
    CHECK(above.Transmitted == white.Transmitted);
}
