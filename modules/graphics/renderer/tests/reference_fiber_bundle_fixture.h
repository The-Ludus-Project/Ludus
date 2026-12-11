#pragma once

#include "../src/internal/reference_fiber.h"
#include "reference_fiber_bundle_layout.h"

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer::fiber_bundle_fixture
{
using namespace foundation;
namespace math = foundation::math;

inline constexpr uint32 NO_STRAND = LUDUS_FIBER_BUNDLE_STRAND_COUNT;

struct Ray final
{
    math::Vector3 OriginWorld;
    math::Vector3 DirectionWorld;
    float32 NearWorld = LUDUS_FIBER_BUNDLE_NEAR;
};

struct Hit final
{
    float32 DistanceWorld = 0;
    uint32 Strand = NO_STRAND;
    bool IsCap = false;
};

struct LinearCapture final
{
    math::Vector3 Radiance;
    math::Vector3 CrossStrand;
};

[[nodiscard]] inline math::Vector3 GetCenterWorld(uint32 strand) noexcept
{
    constexpr float32 LAYER = LUDUS_FIBER_BUNDLE_LAYER_SPACING;
    constexpr float32 INNER = LUDUS_FIBER_BUNDLE_INNER_SPACING;
    constexpr float32 OUTER = LUDUS_FIBER_BUNDLE_OUTER_SPACING;
    constexpr StaticArray<math::Vector3, LUDUS_FIBER_BUNDLE_STRAND_COUNT> CENTERS{{{0, 0, 0},
                                                                                   {0, INNER, LAYER},
                                                                                   {0, -INNER, LAYER},
                                                                                   {0, 0, 2 * LAYER},
                                                                                   {0, OUTER, 2 * LAYER},
                                                                                   {0, -OUTER, 2 * LAYER}}};
    return CENTERS[strand];
}

[[nodiscard]] inline Hit TraceCylinder(const Ray& ray, math::Vector3 centerWorld, Hit hit, uint32 strand) noexcept
{
    constexpr float32 RADIUS_SQUARED = LUDUS_FIBER_BUNDLE_RADIUS * LUDUS_FIBER_BUNDLE_RADIUS;
    constexpr float32 HALF_LENGTH = LUDUS_FIBER_BUNDLE_HALF_LENGTH;
    const math::Vector3 relativeWorld = ray.OriginWorld - centerWorld;
    const math::Vector2 radialOriginWorld{relativeWorld.Y, relativeWorld.Z};
    const math::Vector2 radialDirectionWorld{ray.DirectionWorld.Y, ray.DirectionWorld.Z};
    const float32 slope = math::Dot(radialDirectionWorld, radialDirectionWorld);
    if (slope > 0)
    {
        const float32 closest = -math::Dot(radialOriginWorld, radialDirectionWorld) / slope;
        const math::Vector2 radialClosestWorld = radialOriginWorld + radialDirectionWorld * closest;
        const float32 discriminant = RADIUS_SQUARED - math::Dot(radialClosestWorld, radialClosestWorld);
        if (discriminant >= 0)
        {
            const float32 halfWidth = math::Sqrt(discriminant / slope);
            for (const float32 side : {-1.0F, 1.0F})
            {
                const float32 distance = closest + side * halfWidth;
                const float32 axial = relativeWorld.X + ray.DirectionWorld.X * distance;
                if (distance >= ray.NearWorld && distance < hit.DistanceWorld && math::Abs(axial) <= HALF_LENGTH)
                {
                    hit = {distance, strand, false};
                }
            }
        }
    }
    if (ray.DirectionWorld.X != 0)
    {
        for (const float32 side : {-1.0F, 1.0F})
        {
            const float32 distance = (side * HALF_LENGTH - relativeWorld.X) / ray.DirectionWorld.X;
            const math::Vector2 radialWorld = radialOriginWorld + radialDirectionWorld * distance;
            if (distance >= ray.NearWorld && distance < hit.DistanceWorld &&
                math::Dot(radialWorld, radialWorld) <= RADIUS_SQUARED)
            {
                hit = {distance, strand, true};
            }
        }
    }
    return hit;
}

struct BundleTraversal final
{
    uint32 StrandCount;
    uint32 SkippedStrand;
};

[[nodiscard]] inline Hit TraceBundle(const Ray& ray, BundleTraversal traversal) noexcept
{
    Hit nearest{LUDUS_FIBER_BUNDLE_FAR_WORLD};
    for (uint32 strand = 0; strand < traversal.StrandCount; ++strand)
    {
        // One near-field event already accounts for propagation through the
        // current straight fiber. Resume tracing at the first different fiber.
        if (strand != traversal.SkippedStrand)
        {
            nearest = TraceCylinder(ray, GetCenterWorld(strand), nearest, strand);
        }
    }
    return nearest;
}

[[nodiscard]] inline Ray GetCylinderProbeRay(uint32 index) noexcept
{
    constexpr float32 RADIUS = LUDUS_FIBER_BUNDLE_RADIUS;
    constexpr float32 EPSILON = LUDUS_FIBER_BUNDLE_TANGENCY_OFFSET;
    constexpr float32 CAMERA_Z = LUDUS_FIBER_BUNDLE_CAMERA_Z;
    constexpr StaticArray<Ray, LUDUS_FIBER_BUNDLE_CYLINDER_PROBES> RAYS{{
        {{0, 0.5F * RADIUS, CAMERA_Z}, {0, 0, 1}},
        {{0, RADIUS - EPSILON, CAMERA_Z}, {0, 0, 1}},
        {{0, RADIUS + EPSILON, CAMERA_Z}, {0, 0, 1}},
        {{CAMERA_Z, 0, 0}, {1, 0, 0}},
        {{0, 0, CAMERA_Z}, {0, 0, 1}, -CAMERA_Z},
        {{0, RADIUS, CAMERA_Z}, {0, 0, 1}},
        {{-0.5F, 0.5F * RADIUS, -2 * RADIUS},
         {LUDUS_FIBER_BUNDLE_GRAZING_DIRECTION_X, 0, LUDUS_FIBER_BUNDLE_GRAZING_DIRECTION_Z}},
        {{CAMERA_Z, RADIUS + EPSILON, 0}, {1, 0, 0}},
    }};
    return RAYS[index];
}

[[nodiscard]] inline math::Vector4 ReadCylinderProbe(uint32 index) noexcept
{
    const Ray ray = GetCylinderProbeRay(index);
    const Hit hit = TraceCylinder(ray, {}, {LUDUS_FIBER_BUNDLE_FAR_WORLD}, 0);
    if (hit.Strand == NO_STRAND)
    {
        return {};
    }
    const math::Vector3 positionWorld = ray.OriginWorld + ray.DirectionWorld * hit.DistanceWorld;
    if (hit.IsCap == true)
    {
        return {positionWorld.X < 0 ? -1.0F : 1.0F, 0, 0, hit.DistanceWorld};
    }
    return {0,
            positionWorld.Y / LUDUS_FIBER_BUNDLE_RADIUS,
            positionWorld.Z / LUDUS_FIBER_BUNDLE_RADIUS,
            hit.DistanceWorld};
}

[[nodiscard]] inline LinearCapture RenderCapture(uint32 scope) noexcept
{
    const uint32 scenario = (scope / LUDUS_FIBER_BUNDLE_PIXELS) % LUDUS_FIBER_BUNDLE_SCENARIOS;
    const uint32 pixel = scope % LUDUS_FIBER_BUNDLE_PIXELS;
    constexpr math::RandomKey KEY{(uint64{LUDUS_FIBER_BUNDLE_KEY_HIGH} << 32) | LUDUS_FIBER_BUNDLE_KEY_LOW};
    constexpr float32 VARIANCE = 0.085F;
    constexpr float32 AZIMUTHAL_SCALE = 0.15F;
    constexpr float32 TILT_RADIANS = 0.035F;
    constexpr float32 INDEX = 1.55F;
    constexpr math::Vector3 DARK{0.9F, 1.3F, 1.8F};
    constexpr math::Vector3 LIGHT{0.04F, 0.07F, 0.11F};
    constexpr math::Vector3 ABSORBING{3.0F, 4.0F, 5.0F};
    constexpr math::Vector3 TANGENT_WORLD{1, 0, 0};
    const math::Vector3 absorption = scenario == LUDUS_FIBER_BUNDLE_ABSORBING ? ABSORBING
                                     : scenario == 0                          ? DARK
                                                                              : LIGHT;
    const uint32 count = scenario == 0                           ? 1U
                         : scenario == LUDUS_FIBER_BUNDLE_SPARSE ? LUDUS_FIBER_BUNDLE_SPARSE_STRAND_COUNT
                                                                 : LUDUS_FIBER_BUNDLE_STRAND_COUNT;
    const internal::ReferenceFiberParameters fiber{absorption, INDEX, VARIANCE, AZIMUTHAL_SCALE, TILT_RADIANS};
    LinearCapture total;
    constexpr float32 PIXEL_CENTER = (LUDUS_FIBER_BUNDLE_PIXELS - 1) * 0.5F;
    const float32 yWorld = (float32(pixel) - PIXEL_CENTER) * LUDUS_FIBER_BUNDLE_PIXEL_STEP;
    for (uint32 sample = 0; sample < LUDUS_FIBER_BUNDLE_SAMPLES; ++sample)
    {
        Ray ray{{0, yWorld, LUDUS_FIBER_BUNDLE_CAMERA_Z}, {0, 0, 1}};
        math::Vector3 weight{1, 1, 1};
        uint32 previous = NO_STRAND;
        bool hasCrossedStrands = false;
        for (uint32 depth = 0; depth <= LUDUS_FIBER_BUNDLE_DEPTH; ++depth)
        {
            const Hit hit = TraceBundle(ray, { .StrandCount = count, .SkippedStrand = previous });
            if (hit.Strand == NO_STRAND)
            {
                const float32 backlight = math::Max(ray.DirectionWorld.Z, 0.0F);
                const math::Vector3 luminance = weight * (backlight * backlight);
                total.Radiance = total.Radiance + luminance;
                if (hasCrossedStrands == true)
                {
                    total.CrossStrand = total.CrossStrand + luminance;
                }
                break;
            }
            // The finite caps are opaque in this control. Side events use the
            // near-field fiber model in the view's transverse frame.
            if (hit.IsCap == true || depth == LUDUS_FIBER_BUNDLE_DEPTH)
            {
                break;
            }
            hasCrossedStrands = hasCrossedStrands || previous != NO_STRAND;
            previous = hit.Strand;
            const math::Vector3 positionWorld = ray.OriginWorld + ray.DirectionWorld * hit.DistanceWorld;
            const math::Vector3 viewWorld = -ray.DirectionWorld;
            math::Vector3 facingWorld;
            if (math::TryNormalize({0, viewWorld.Y, viewWorld.Z}, facingWorld) != math::MathStatus::Success)
            {
                break;
            }
            const math::Vector3 bitangentWorld = math::Cross(TANGENT_WORLD, facingWorld);
            const math::Vector3 radialWorld = positionWorld - GetCenterWorld(hit.Strand);
            const float32 signedOffset =
                math::Clamp(math::Dot(radialWorld, bitangentWorld) / LUDUS_FIBER_BUNDLE_RADIUS, -1.0F, 1.0F);
            const math::Vector3 viewTangent{viewWorld.X, math::Dot(viewWorld, facingWorld), 0};
            const uint32 event = sample * LUDUS_FIBER_BUNDLE_DEPTH + depth;
            const math::Vector4 draws{math::SampleFloat01(KEY, {scope, event, 0}),
                                      math::SampleFloat01(KEY, {scope, event, 1}),
                                      math::SampleFloat01(KEY, {scope, event, 2}),
                                      math::SampleFloat01(KEY, {scope, event, 3})};
            const internal::ReferenceFiberSample next =
                internal::SampleReferenceFiber(fiber, signedOffset, viewTangent, draws);
            weight = math::Hadamard(weight, next.Weight);
            const math::Vector3 directionWorld = TANGENT_WORLD * next.DirectionTangent.X +
                                                 facingWorld * next.DirectionTangent.Y +
                                                 bitangentWorld * next.DirectionTangent.Z;
            ray = {positionWorld, directionWorld};
        }
    }
    return {total.Radiance / LUDUS_FIBER_BUNDLE_SAMPLES, total.CrossStrand / LUDUS_FIBER_BUNDLE_SAMPLES};
}
} // namespace ludus::graphics::renderer::fiber_bundle_fixture
