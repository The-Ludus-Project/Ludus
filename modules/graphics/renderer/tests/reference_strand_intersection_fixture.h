#pragma once

#include "../src/internal/reference_strand_intersection.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::graphics::renderer::strand_intersection_fixture
{
using namespace foundation;

struct StrandProbe final
{
    std::string_view Name;
    internal::ReferenceStrandSpan Span;
    internal::ReferenceStrandRay Ray;
    internal::ReferenceStrandHit Expected;
    internal::ReferenceStrandIntersection Status;
};

// Independent exact-control and 80-digit expected values from
// scripts/python/benchmark_strand_intersections.py, expressed in the ray frame.
inline constexpr usize PROBE_COUNT = 16;
inline constexpr StaticArray<StrandProbe, PROBE_COUNT> PROBES
{
{
    {
        .Name = "tapered_cubic",
        .Span =
        {
            .CurveWorld = {{{0.22F, 0.002F, 2.0F}, {-0.1133333333F, 0.002333333333F, 3.0F}, {-0.1133333333F, 0.001F, 4.166666667F}, {0.32F, 0.001F, 5.4F}}},
            .StartRadiusWorld = 0.015F,
            .EndRadiusWorld = 0.009F,
            .Strand = 1,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {-0.113735622F, -0.000360250382F, 0.9935109856F},
            .NormalWorld = {-0.9830193574F, -0.1463057535F, -0.1107590601F},
            .DistanceWorld = 2.938383901F,
            .Parameter = 0.2992575689F,
            .SignedOffset = -0.1431916199F,
            .Strand = 1,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "straight_side",
        .Span =
        {
            .CurveWorld = {{{0.06F, -1.0F, 2.0F}, {0.06F, -0.3333333333F, 2.0F}, {0.06F, 0.3333333333F, 2.0F}, {0.06F, 1.0F, 2.0F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 2,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.0F, 1.0F, 0.0F},
            .NormalWorld = {-0.6F, 0.0F, -0.8F},
            .DistanceWorld = 1.92F,
            .Parameter = 0.5F,
            .SignedOffset = -0.6F,
            .Strand = 2,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "inside_tangency",
        .Span =
        {
            .CurveWorld = {{{0.099999F, -1.0F, 2.0F}, {0.099999F, -0.3333333333F, 2.0F}, {0.099999F, 0.3333333333F, 2.0F}, {0.099999F, 1.0F, 2.0F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 3,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.0F, 1.0F, 0.0F},
            .NormalWorld = {-0.99999F, 0.0F, -0.004472124775F},
            .DistanceWorld = 1.999552788F,
            .Parameter = 0.5F,
            .SignedOffset = -0.99999F,
            .Strand = 3,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "tangent",
        .Span =
        {
            .CurveWorld = {{{0.1F, -1.0F, 2.0F}, {0.1F, -0.3333333333F, 2.0F}, {0.1F, 0.3333333333F, 2.0F}, {0.1F, 1.0F, 2.0F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 4,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.0F, 1.0F, 0.0F},
            .NormalWorld = {-1.0F, 0.0F, 0.0F},
            .DistanceWorld = 2.0F,
            .Parameter = 0.5F,
            .SignedOffset = -1.0F,
            .Strand = 4,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "outside_tangency",
        .Span =
        {
            .CurveWorld = {{{0.100001F, -1.0F, 2.0F}, {0.100001F, -0.3333333333F, 2.0F}, {0.100001F, 0.3333333333F, 2.0F}, {0.100001F, 1.0F, 2.0F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 5,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected = {},
        .Status = internal::ReferenceStrandIntersection::Miss,
    },
    {
        .Name = "axial_cap",
        .Span =
        {
            .CurveWorld = {{{0.06F, 0.0F, 2.0F}, {0.06F, 0.0F, 2.333333333F}, {0.06F, 0.0F, 2.666666667F}, {0.06F, 0.0F, 3.0F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 6,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.0F, 0.0F, 1.0F},
            .NormalWorld = {-0.0F, -0.0F, -1.0F},
            .DistanceWorld = 2.0F,
            .Parameter = 0.0F,
            .SignedOffset = 0.0F,
            .Strand = 6,
            .IsCap = true,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "grazing_along_axis",
        .Span =
        {
            .CurveWorld = {{{0.11F, 0.0F, 2.0F}, {0.1016666667F, 0.0F, 3.0F}, {0.09333333333F, 0.0F, 4.0F}, {0.085F, 0.0F, 5.0F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 7,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {-0.008333043997F, 0.0F, 0.9999652796F},
            .NormalWorld = {-0.9999652796F, 0.0F, -0.008333043997F},
            .DistanceWorld = 3.199583341F,
            .Parameter = 0.4001388817F,
            .SignedOffset = 0.0F,
            .Strand = 7,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "straight_side_rotated",
        .Span =
        {
            .CurveWorld = {{{3.036F, -1.4F, 1.452F}, {3.036F, -0.7333333333F, 1.452F}, {3.036F, -0.0666666667F, 1.452F}, {3.036F, 0.6F, 1.452F}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 8,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Origin = {1.4F, -0.4F, 0.3F}, .Direction = {0.8F, 0, 0.6F} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.0F, 1.0F, 0.0F},
            .NormalWorld = {-1, 0, 0},
            .DistanceWorld = 1.92F,
            .Parameter = 0.5F,
            .SignedOffset = -0.6F,
            .Strand = 8,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "tapered_side",
        .Span =
        {
            .CurveWorld = {{{0.02F, -1.0F, 2.0F}, {0.02F, -0.3333333333F, 2.0F}, {0.02F, 0.3333333333F, 2.0F}, {0.02F, 1.0F, 2.0F}}},
            .StartRadiusWorld = 0.04F,
            .EndRadiusWorld = 0.12F,
            .Strand = 9,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.0F, 1.0F, 0.0F},
            .NormalWorld = {-0.2498002397F, -0.03996803835F, -0.9674721682F},
            .DistanceWorld = 1.922540333F,
            .Parameter = 0.5F,
            .SignedOffset = -0.25F,
            .Strand = 9,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "double_crossing",
        .Span =
        {
            .CurveWorld = {{{0.1875F, 0.0F, 2.0F}, {-0.1458333333F, 0.0F, 3.333333333F}, {-0.1458333333F, 0.0F, 4.666666667F}, {0.1875F, 0.0F, 6.0F}}},
            .StartRadiusWorld = 0.005F,
            .EndRadiusWorld = 0.005F,
            .Strand = 10,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {-0.1287823499F, 0.0F, 0.9916728827F},
            .NormalWorld = {-0.9916728827F, 0.0F, -0.1287823499F},
            .DistanceWorld = 2.960446164F,
            .Parameter = 0.2402725189F,
            .SignedOffset = 0.0F,
            .Strand = 10,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "double_crossing_after_near",
        .Span =
        {
            .CurveWorld = {{{0.1875F, 0.0F, 2.0F}, {-0.1458333333F, 0.0F, 3.333333333F}, {-0.1458333333F, 0.0F, 4.666666667F}, {0.1875F, 0.0F, 6.0F}}},
            .StartRadiusWorld = 0.005F,
            .EndRadiusWorld = 0.005F,
            .Strand = 11,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 4.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.1190795174F, 0.0F, 0.9928847207F},
            .NormalWorld = {0.9928847207F, 0.0F, -0.1190795174F},
            .DistanceWorld = 4.958867589F,
            .Parameter = 0.7398657466F,
            .SignedOffset = 0.0F,
            .Strand = 11,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "double_crossing_before_far",
        .Span =
        {
            .CurveWorld = {{{0.1875F, 0.0F, 2.0F}, {-0.1458333333F, 0.0F, 3.333333333F}, {-0.1458333333F, 0.0F, 4.666666667F}, {0.1875F, 0.0F, 6.0F}}},
            .StartRadiusWorld = 0.005F,
            .EndRadiusWorld = 0.005F,
            .Strand = 12,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 2.0F,
        },
        .Expected = {},
        .Status = internal::ReferenceStrandIntersection::Miss,
    },
    {
        .Name = "close_projected_crossings",
        .Span =
        {
            .CurveWorld = {{{1.9992F, 0.0F, 2.0F}, {-0.6674666667F, 0.0F, 3.333333333F}, {-0.6674666667F, 0.0F, 4.666666667F}, {1.9992F, 0.0F, 6.0F}}},
            .StartRadiusWorld = 0.0004F,
            .EndRadiusWorld = 0.0004F,
            .Strand = 13,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {-0.04892137036F, 0.0F, 0.9988026329F},
            .NormalWorld = {-0.9988026329F, 0.0F, -0.04892137036F},
            .DistanceWorld = 3.951000414F,
            .Parameter = 0.4877549956F,
            .SignedOffset = 0.0F,
            .Strand = 13,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "double_crossing_reversed",
        .Span =
        {
            .CurveWorld = {{{0.1875F, 0.0F, 6.0F}, {-0.1458333333F, 0.0F, 4.666666667F}, {-0.1458333333F, 0.0F, 3.333333333F}, {0.1875F, 0.0F, 2.0F}}},
            .StartRadiusWorld = 0.005F,
            .EndRadiusWorld = 0.005F,
            .Strand = 14,
            .Caps = LUDUS_REFERENCE_STRAND_CAP_START | LUDUS_REFERENCE_STRAND_CAP_END,
        },
        .Ray =
        {
            .RayWorld = { .Direction = {0, 0, 1} },
            .MinimumDistanceWorld = 0.0F,
            .MaximumDistanceWorld = 10.0F,
        },
        .Expected =
        {
            .TangentWorld = {0.1287823499F, -0.0F, -0.9916728827F},
            .NormalWorld = {-0.9916728827F, 0.0F, -0.1287823499F},
            .DistanceWorld = 2.960446164F,
            .Parameter = 0.7597274811F,
            .SignedOffset = 0.0F,
            .Strand = 14,
            .IsCap = false,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
    {
        .Name = "axial_surface_continuum",
        .Span =
        {
            .CurveWorld = {{{0.1F, 0, 2}, {0.1F, 0, 3}, {0.1F, 0, 4}, {0.1F, 0, 5}}},
            .StartRadiusWorld = 0.1F,
            .EndRadiusWorld = 0.1F,
            .Strand = 15,
        },
        .Ray = { .RayWorld = { .Direction = {0, 0, 1} }, .MaximumDistanceWorld = 10 },
        .Expected = {},
        .Status = internal::ReferenceStrandIntersection::Unresolved,
    },
    // Hair Curls, fourth continuation of pixel 21 at seed 7. Independent binary64 Newton
    // solve of |o + td - C(u)|² = r² and dot(o + td - C(u), C′(u)) = 0 for the nearer crossing.
    {
        .Name = "nearly_perpendicular_hair_curls",
        .Span =
        {
            .CurveWorld = {{{-3.879195213F, 3.443711519F, 0.3324725032F}, {-3.91874671F, 3.408300161F, 0.3819793463F}, {-3.977793455F, 3.378959894F, 0.4164136648F}, {-4.040788174F, 3.348863602F, 0.425912708F}}},
            .StartRadiusWorld = 0.000444F,
            .EndRadiusWorld = 0.000444F,
            .Strand = 7754,
        },
        .Ray =
        {
            .RayWorld =
            {
                .Origin = {-3.9950459F, 3.289020061F, 0.3291384876F},
                .Direction = {-0.09193732589F, 0.6521662474F, 0.7524803877F},
            },
            .MaximumDistanceWorld = 1000000,
        },
        .Expected =
        {
            .TangentWorld = {-0.865367437F, -0.426614539F, 0.262943405F},
            .NormalWorld = {-0.12900559F, -0.317369497F, -0.939486115F},
            .DistanceWorld = 0.117510871F,
            .Parameter = 0.812061168F,
            .SignedOffset = 0.43160563F,
            .Strand = 7754,
        },
        .Status = internal::ReferenceStrandIntersection::Hit,
    },
}
};
inline void CheckStrandProbe(const StrandProbe& probe,
                             const internal::ReferenceStrandHit& hit,
                             internal::ReferenceStrandIntersection status)
{
    constexpr float32 DISTANCE_TOLERANCE_WORLD = 0.000025F;
    constexpr float32 NORMAL_TOLERANCE = 0.002F;
    constexpr float32 PARAMETER_TOLERANCE = 0.000025F;
    CAPTURE(probe.Name, status, probe.Status, hit.DistanceWorld, probe.Expected.DistanceWorld);
    REQUIRE(status == probe.Status);
    if (status != internal::ReferenceStrandIntersection::Hit)
    {
        return;
    }
    CHECK(math::Abs(hit.DistanceWorld - probe.Expected.DistanceWorld) <= DISTANCE_TOLERANCE_WORLD);
    CHECK(math::Abs(hit.Parameter - probe.Expected.Parameter) <= PARAMETER_TOLERANCE);
    CHECK(math::Abs(hit.SignedOffset - probe.Expected.SignedOffset) <= NORMAL_TOLERANCE);
    CHECK(math::Length(hit.TangentWorld - probe.Expected.TangentWorld) <= NORMAL_TOLERANCE);
    CHECK(math::Length(hit.NormalWorld - probe.Expected.NormalWorld) <= NORMAL_TOLERANCE);
    CHECK(hit.Strand == probe.Expected.Strand);
    CHECK(hit.IsCap == probe.Expected.IsCap);
}
} // namespace ludus::graphics::renderer::strand_intersection_fixture
