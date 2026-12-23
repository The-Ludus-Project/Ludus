// Generated from ray_bvh_box.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 3rd ed.,
// §3.9.2, https://pbr-book.org/3ed-2018/Shapes/Managing_Rounding_Error:
// the widened slab exit keeps a hit after float32 rounding.
// 1 + 2 * gamma(3), gamma(n) = n * epsilon / (1 - n * epsilon), epsilon = 2^-24.
#line 7 "ray_bvh_box.lusl"
static const float BVH_SLAB_EXIT_SCALE = 1.00000036f;
#line 9 "ray_bvh_box.lusl"
struct BvhRay
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinimumDistanceWorld;
    float MaximumDistanceWorld;
};
bool TryIntersectBvhBox(BvhRay ray, float3 minimumWorld, float3 maximumWorld, float maximumDistanceWorld, out float outEntryDistanceWorld)
{
#line 22 "ray_bvh_box.lusl"
    outEntryDistanceWorld = 0.0f;
    if (any(minimumWorld > maximumWorld) == true)
    {
#line 24 "ray_bvh_box.lusl"
        return false;
    }
#line 25 "ray_bvh_box.lusl"
    float entry = ray.MinimumDistanceWorld;
    float exit = maximumDistanceWorld * BVH_SLAB_EXIT_SCALE;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        float origin = ray.OriginWorld[axis];
        float direction = ray.DirectionWorld[axis];
        if (direction == 0.0f)
        {
            if ((origin < minimumWorld[axis]) || (origin > maximumWorld[axis]))
            {
#line 34 "ray_bvh_box.lusl"
                return false;
            }
#line 35 "ray_bvh_box.lusl"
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
        {
#line 48 "ray_bvh_box.lusl"
            return false;
        }
    }
#line 50 "ray_bvh_box.lusl"
    outEntryDistanceWorld = entry;
    return true;
}
#line 54 "ray_bvh_box.lusl"
bool IntersectBvhBox(BvhRay ray, float3 minimumWorld, float3 maximumWorld, float maximumDistanceWorld)
{
    float entryDistanceWorld;
    return TryIntersectBvhBox(ray, minimumWorld, maximumWorld, maximumDistanceWorld, entryDistanceWorld);
}
// clang-format on
