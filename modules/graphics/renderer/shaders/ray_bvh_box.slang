#pragma once

// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 3rd ed.,
// §3.9.2, https://pbr-book.org/3ed-2018/Shapes/Managing_Rounding_Error:
// the widened slab exit keeps a hit after float32 rounding.
// 1 + 2 * gamma(3), gamma(n) = n * epsilon / (1 - n * epsilon), epsilon = 2^-24.
static const float BVH_SLAB_EXIT_SCALE = 1.00000036;

struct BvhRay
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinimumDistanceWorld;
    float MaximumDistanceWorld;
};
bool TryIntersectBvhBox(BvhRay ray,
                        float3 minimumWorld,
                        float3 maximumWorld,
                        float maximumDistanceWorld,
                        out float outEntryDistanceWorld)
{
    outEntryDistanceWorld = 0;
    if (any(minimumWorld > maximumWorld))
        return false;
    float entry = ray.MinimumDistanceWorld;
    float exit = maximumDistanceWorld * BVH_SLAB_EXIT_SCALE;
    for (uint axis = 0; axis < 3; ++axis)
    {
        float origin = ray.OriginWorld[axis];
        float direction = ray.DirectionWorld[axis];
        if (direction == 0)
        {
            if (origin < minimumWorld[axis] || origin > maximumWorld[axis])
                return false;
            continue;
        }
        float near = (minimumWorld[axis] - origin) / direction;
        float far = (maximumWorld[axis] - origin) / direction;
        if (near > far)
        {
            float swapped = near;
            near = far;
            far = swapped;
        }
        entry = max(entry, near);
        exit = min(exit, far * BVH_SLAB_EXIT_SCALE);
        if (entry > exit)
            return false;
    }
    outEntryDistanceWorld = entry;
    return true;
}

bool IntersectBvhBox(BvhRay ray, float3 minimumWorld, float3 maximumWorld, float maximumDistanceWorld)
{
    float entryDistanceWorld;
    return TryIntersectBvhBox(ray, minimumWorld, maximumWorld, maximumDistanceWorld, entryDistanceWorld);
}
