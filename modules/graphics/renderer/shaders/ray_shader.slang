// Generated from ray_shader.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Callback data for the Ray/Color render-graph profile.
#if defined(LUDUS_SCENE_RAY_INTERFACE)
#else
#line 5 "ray_shader.lusl"
struct Ray
{
    float3 OriginWorld;
    float MinDistanceWorld;
    float3 DirectionWorld;
    float MaxDistanceWorld;
};
struct RayLaunch
{
    uint2 PositionPixel;
    uint2 ExtentPixel;
    Ray CameraRay;
};
#endif
#line 25 "ray_shader.lusl"
struct RayHit
{
    Ray IncomingRay;
    float3 PositionWorld;
    float DistanceWorld;
    float3 NormalWorld;
    uint Primitive;
    float2 Barycentric;
    float4 Color;
};
// clang-format on
