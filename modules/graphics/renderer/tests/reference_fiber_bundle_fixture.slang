#include "reference_fiber_bundle_layout.h"

struct FiberBundleRay
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float NearWorld;
};

struct FiberBundleHit
{
    float DistanceWorld;
    uint Strand;
    bool IsCap;
};

struct FiberBundleCapture
{
    float3 Radiance;
    float3 CrossStrand;
};

float3 GetFiberBundleCenterWorld(uint strand)
{
    const float LAYER = LUDUS_FIBER_BUNDLE_LAYER_SPACING;
    const float INNER = LUDUS_FIBER_BUNDLE_INNER_SPACING;
    const float OUTER = LUDUS_FIBER_BUNDLE_OUTER_SPACING;
    const float3 CENTERS[LUDUS_FIBER_BUNDLE_STRAND_COUNT] = {
        float3(0, 0, 0),
        float3(0, INNER, LAYER),
        float3(0, -INNER, LAYER),
        float3(0, 0, 2 * LAYER),
        float3(0, OUTER, 2 * LAYER),
        float3(0, -OUTER, 2 * LAYER),
    };
    return CENTERS[strand];
}

FiberBundleHit TraceFiberBundleCylinder(in FiberBundleRay ray, in float3 centerWorld, FiberBundleHit hit, uint strand)
{
    const float RADIUS_SQUARED = LUDUS_FIBER_BUNDLE_RADIUS * LUDUS_FIBER_BUNDLE_RADIUS;
    const float HALF_LENGTH = LUDUS_FIBER_BUNDLE_HALF_LENGTH;
    float3 relativeWorld = ray.OriginWorld - centerWorld;
    float2 radialOriginWorld = relativeWorld.yz;
    float2 radialDirectionWorld = ray.DirectionWorld.yz;
    float slope = dot(radialDirectionWorld, radialDirectionWorld);
    if (slope > 0)
    {
        float closest = -dot(radialOriginWorld, radialDirectionWorld) / slope;
        float2 radialClosestWorld = radialOriginWorld + radialDirectionWorld * closest;
        float discriminant = RADIUS_SQUARED - dot(radialClosestWorld, radialClosestWorld);
        if (discriminant >= 0)
        {
            float halfWidth = sqrt(discriminant / slope);
            for (int side = -1; side <= 1; side += 2)
            {
                float distance = closest + float(side) * halfWidth;
                float axial = relativeWorld.x + ray.DirectionWorld.x * distance;
                if (distance >= ray.NearWorld && distance < hit.DistanceWorld && abs(axial) <= HALF_LENGTH)
                {
                    hit.DistanceWorld = distance;
                    hit.Strand = strand;
                    hit.IsCap = false;
                }
            }
        }
    }
    if (ray.DirectionWorld.x != 0)
    {
        for (int side = -1; side <= 1; side += 2)
        {
            float distance = (float(side) * HALF_LENGTH - relativeWorld.x) / ray.DirectionWorld.x;
            float2 radialWorld = radialOriginWorld + radialDirectionWorld * distance;
            if (distance >= ray.NearWorld && distance < hit.DistanceWorld &&
                dot(radialWorld, radialWorld) <= RADIUS_SQUARED)
            {
                hit.DistanceWorld = distance;
                hit.Strand = strand;
                hit.IsCap = true;
            }
        }
    }
    return hit;
}

FiberBundleHit TraceFiberBundle(in FiberBundleRay ray, uint count, uint previous)
{
    FiberBundleHit nearest;
    nearest.DistanceWorld = LUDUS_FIBER_BUNDLE_FAR_WORLD;
    nearest.Strand = LUDUS_FIBER_BUNDLE_STRAND_COUNT;
    nearest.IsCap = false;
    for (uint strand = 0; strand < count; ++strand)
    {
        if (strand != previous)
        {
            nearest = TraceFiberBundleCylinder(ray, GetFiberBundleCenterWorld(strand), nearest, strand);
        }
    }
    return nearest;
}

float4 ReadFiberBundleCylinderProbe(uint index)
{
    const float RADIUS = LUDUS_FIBER_BUNDLE_RADIUS;
    const float EPSILON = LUDUS_FIBER_BUNDLE_TANGENCY_OFFSET;
    const float CAMERA_Z = LUDUS_FIBER_BUNDLE_CAMERA_Z;
    const float3 ORIGINS_WORLD[LUDUS_FIBER_BUNDLE_CYLINDER_PROBES] = {
        float3(0, 0.5 * RADIUS, CAMERA_Z),
        float3(0, RADIUS - EPSILON, CAMERA_Z),
        float3(0, RADIUS + EPSILON, CAMERA_Z),
        float3(CAMERA_Z, 0, 0),
        float3(0, 0, CAMERA_Z),
        float3(0, RADIUS, CAMERA_Z),
        float3(-0.5, 0.5 * RADIUS, -2 * RADIUS),
        float3(CAMERA_Z, RADIUS + EPSILON, 0),
    };
    const uint END_CAP = 3;
    const uint FAR_ROOT = 4;
    const uint GRAZING_SIDE = 6;
    const uint CAP_MISS = 7;
    FiberBundleRay ray;
    ray.OriginWorld = ORIGINS_WORLD[index];
    ray.DirectionWorld = index == END_CAP || index == CAP_MISS ? float3(1, 0, 0) : float3(0, 0, 1);
    if (index == GRAZING_SIDE)
        ray.DirectionWorld = float3(LUDUS_FIBER_BUNDLE_GRAZING_DIRECTION_X, 0, LUDUS_FIBER_BUNDLE_GRAZING_DIRECTION_Z);
    ray.NearWorld = index == FAR_ROOT ? -CAMERA_Z : LUDUS_FIBER_BUNDLE_NEAR;
    FiberBundleHit hit;
    hit.DistanceWorld = LUDUS_FIBER_BUNDLE_FAR_WORLD;
    hit.Strand = LUDUS_FIBER_BUNDLE_STRAND_COUNT;
    hit.IsCap = false;
    hit = TraceFiberBundleCylinder(ray, 0, hit, 0);
    if (hit.Strand == LUDUS_FIBER_BUNDLE_STRAND_COUNT)
        return 0;
    float3 positionWorld = ray.OriginWorld + ray.DirectionWorld * hit.DistanceWorld;
    if (hit.IsCap == true)
        return float4(positionWorld.x < 0 ? -1 : 1, 0, 0, hit.DistanceWorld);
    return float4(0, positionWorld.yz / LUDUS_FIBER_BUNDLE_RADIUS, hit.DistanceWorld);
}

FiberBundleCapture RenderFiberBundle(uint scenario, uint pixel, uint scope)
{
    const uint2 KEY = uint2(LUDUS_FIBER_BUNDLE_KEY_LOW, LUDUS_FIBER_BUNDLE_KEY_HIGH);
    const float VARIANCE = 0.085;
    const float AZIMUTHAL_SCALE = 0.15;
    const float TILT_RADIANS = 0.035;
    const float INDEX = 1.55;
    const float3 DARK = float3(0.9, 1.3, 1.8);
    const float3 LIGHT = float3(0.04, 0.07, 0.11);
    const float3 ABSORBING = float3(3, 4, 5);
    const float3 TANGENT_WORLD = float3(1, 0, 0);
    const uint NO_STRAND = LUDUS_FIBER_BUNDLE_STRAND_COUNT;
    float3 absorption = scenario == LUDUS_FIBER_BUNDLE_ABSORBING ? ABSORBING : scenario == 0 ? DARK : LIGHT;
    uint count = scenario == 0                           ? 1
                 : scenario == LUDUS_FIBER_BUNDLE_SPARSE ? LUDUS_FIBER_BUNDLE_SPARSE_STRAND_COUNT
                                                         : LUDUS_FIBER_BUNDLE_STRAND_COUNT;
    ReferenceFiberParameters fiber;
    fiber.Absorption = absorption;
    fiber.Index = INDEX;
    fiber.Variance = VARIANCE;
    fiber.AzimuthalScale = AZIMUTHAL_SCALE;
    fiber.TiltRadians = TILT_RADIANS;
    FiberBundleCapture total;
    total.Radiance = 0;
    total.CrossStrand = 0;
    const float PIXEL_CENTER = (LUDUS_FIBER_BUNDLE_PIXELS - 1) * 0.5;
    float yWorld = (float(pixel) - PIXEL_CENTER) * LUDUS_FIBER_BUNDLE_PIXEL_STEP;
    for (uint sample = 0; sample < LUDUS_FIBER_BUNDLE_SAMPLES; ++sample)
    {
        FiberBundleRay ray;
        ray.OriginWorld = float3(0, yWorld, LUDUS_FIBER_BUNDLE_CAMERA_Z);
        ray.DirectionWorld = float3(0, 0, 1);
        ray.NearWorld = LUDUS_FIBER_BUNDLE_NEAR;
        float3 weight = 1;
        uint previous = NO_STRAND;
        bool hasCrossedStrands = false;
        for (uint depth = 0; depth <= LUDUS_FIBER_BUNDLE_DEPTH; ++depth)
        {
            FiberBundleHit hit = TraceFiberBundle(ray, count, previous);
            if (hit.Strand == NO_STRAND)
            {
                float backlight = max(ray.DirectionWorld.z, 0);
                float3 luminance = weight * (backlight * backlight);
                total.Radiance += luminance;
                if (hasCrossedStrands == true)
                {
                    total.CrossStrand += luminance;
                }
                break;
            }
            if (hit.IsCap == true || depth == LUDUS_FIBER_BUNDLE_DEPTH)
                break;
            hasCrossedStrands = hasCrossedStrands || previous != NO_STRAND;
            previous = hit.Strand;
            float3 positionWorld = ray.OriginWorld + ray.DirectionWorld * hit.DistanceWorld;
            float3 viewWorld = -ray.DirectionWorld;
            float3 transverseWorld = float3(0, viewWorld.yz);
            if (dot(transverseWorld, transverseWorld) == 0)
                break;
            float3 facingWorld = normalize(transverseWorld);
            float3 bitangentWorld = cross(TANGENT_WORLD, facingWorld);
            float3 radialWorld = positionWorld - GetFiberBundleCenterWorld(hit.Strand);
            float signedOffset = clamp(dot(radialWorld, bitangentWorld) / LUDUS_FIBER_BUNDLE_RADIUS, -1, 1);
            float3 viewTangent = float3(viewWorld.x, dot(viewWorld, facingWorld), 0);
            uint event = sample * LUDUS_FIBER_BUNDLE_DEPTH + depth;
            RandomAddress address = MakeRandomAddress(uint2(scope, 0), event, 0);
            uint4 block = Philox4x32(PackRandomCounter(address, 0), KEY);
            float4 draws =
                float4(RandomFloat01(block.x), RandomFloat01(block.y), RandomFloat01(block.z), RandomFloat01(block.w));
            ReferenceFiberSample next = SampleReferenceFiber(fiber, signedOffset, viewTangent, draws);
            weight *= next.Weight;
            ray.OriginWorld = positionWorld;
            ray.DirectionWorld = TANGENT_WORLD * next.DirectionTangent.x + facingWorld * next.DirectionTangent.y +
                                 bitangentWorld * next.DirectionTangent.z;
        }
    }
    total.Radiance /= LUDUS_FIBER_BUNDLE_SAMPLES;
    total.CrossStrand /= LUDUS_FIBER_BUNDLE_SAMPLES;
    return total;
}
