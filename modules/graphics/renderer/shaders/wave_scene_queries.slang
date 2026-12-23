// Generated from wave_scene_queries.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// SceneContext, TriangleData and the immutable GeometryHierarchy API are supplied by scene_shader.slang.
// Thanks to Steinberg and Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF45(2),
// e70322 (2026), Section4.2, https://doi.org/10.1111/cgf.70322 . Match wave_scene_queries.cpp's two walks.
#include "elliptical_cone.slang"
#include "renderer_reference_layout.h"
#include "wave_scene_layout.h"
typealias LudusWaveSceneQueriesArray142 = uint[256];
ConeTriangleIntersection LudusWaveSceneQueriesZero0()
{
    ConeTriangleIntersection value;
    value.IsHit = false;
    value.NearWorld = 0.0f;
    value.FarWorld = 0.0f;
    value.NearBarycentric = float3(0.0f);
    value.FarBarycentric = float3(0.0f);
    return value;
}
WaveRegionBounds LudusWaveSceneQueriesInit1(float luslParameter0, float luslParameter1, bool luslParameter2)
{
    WaveRegionBounds value;
    value.NearestWorld = luslParameter0;
    value.NearestFarWorld = luslParameter1;
    value.HasHit = luslParameter2;
    return value;
}
EllipticalCone LudusWaveSceneQueriesZero2()
{
    EllipticalCone value;
    value.OriginWorld = float3(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.AxisXWorld = float3(0.0f);
    value.RadiusWorld = 0.0f;
    value.Slope = 0.0f;
    value.MinorToMajor = 0.0f;
    value.NearWorld = 0.0f;
    value.FarWorld = 0.0f;
    return value;
}
LudusWaveSceneQueriesArray142 LudusWaveSceneQueriesZero3()
{
    LudusWaveSceneQueriesArray142 value;
    for (uint i = 0u; i < 256u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
WaveInteractionRegion LudusWaveSceneQueriesZero4()
{
    WaveInteractionRegion value;
    value.Frustum = LudusWaveSceneQueriesZero2();
    value.Triangles = LudusWaveSceneQueriesZero3();
    value.TriangleCount = 0u;
    return value;
}
#line 3 "wave_scene_queries.lusl"
static const uint WAVE_SCENE_QUERIES_REFERENCE_STACK_SIZE = 64u;
static const uint WAVE_SCENE_QUERIES_WAVE_REGION_TRIANGLES = 256u;
#line 87 "wave_scene_queries.lusl"
enum class WaveQuery : uint
{
    Ready = 0u,
    Invalid = 1u,
    Capacity = 2u,
    PropagationCapacity = 3u,
    EscapeCapacity = 4u,
    Unsupported = 5u,
};
struct WaveInteractionRegion
{
    EllipticalCone Frustum;
    uint Triangles[256];
    uint TriangleCount;
};
enum class WaveRegionWalk : uint
{
    Locate = 0u,
    Gather = 1u,
    Probe = 2u,
};
struct WaveRegionBounds
{
    float NearestWorld;
    float NearestFarWorld;
    bool HasHit;
};
WaveQuery WalkWaveRegion(SceneContext scene, EllipticalCone cone, WaveRegionWalk mode, inout WaveRegionBounds inoutBounds, inout WaveInteractionRegion inoutRegion)
{
#line 120 "wave_scene_queries.lusl"
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    if (nodeCount == 0u)
    {
#line 122 "wave_scene_queries.lusl"
        return WaveQuery::Ready;
    }
#line 123 "wave_scene_queries.lusl"
    uint stack[64];
    uint stackCount = 1u;
    stack[0u] = 0u;
    while (stackCount > 0u)
    {
        stackCount--;
        uint nodeIndex = stack[stackCount];
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if ((nodeIndex >= nodeCount) || (node.IsValid == false))
        {
#line 132 "wave_scene_queries.lusl"
            return WaveQuery::Invalid;
        }
#line 133 "wave_scene_queries.lusl"
        EllipticalCone clipped = cone;
        if (mode == WaveRegionWalk::Locate)
        {
#line 135 "wave_scene_queries.lusl"
            clipped.FarWorld = inoutBounds.NearestWorld;
        }
#line 136 "wave_scene_queries.lusl"
        bool canIntersect;
        if (TryTestEllipticalConeBounds(clipped, node.MinimumWorld, node.MaximumWorld, canIntersect) == false)
        {
#line 138 "wave_scene_queries.lusl"
            return WaveQuery::Invalid;
        }
#line 139 "wave_scene_queries.lusl"
        if (canIntersect == false)
        {
#line 140 "wave_scene_queries.lusl"
            continue;
        }
#line 141 "wave_scene_queries.lusl"
        if (node.TriangleCount == 0u)
        {
            if (stackCount > 62u)
            {
#line 144 "wave_scene_queries.lusl"
                return WaveQuery::Invalid;
            }
#line 145 "wave_scene_queries.lusl"
            stack[stackCount] = node.Right;
            stackCount++;
            stack[stackCount] = node.Left;
            stackCount++;
            continue;
        }
        for (uint slot = 0u; slot < node.TriangleCount; slot++)
        {
            uint triangleIndex = GetGeometryHierarchyTriangle(scene, node.FirstTriangle + slot);
            TriangleData triangle = GetTriangle(scene, triangleIndex);
            if (triangle.IsValid == false)
            {
#line 156 "wave_scene_queries.lusl"
                return WaveQuery::Invalid;
            }
#line 157 "wave_scene_queries.lusl"
            ConeTriangle geometry;
            geometry.FirstWorld = triangle.Position0World;
            geometry.SecondWorld = triangle.Position1World;
            geometry.ThirdWorld = triangle.Position2World;
            ConeTriangleIntersection intersection = LudusWaveSceneQueriesZero0();
            if (TryIntersectEllipticalConeTriangle(clipped, geometry, intersection) == false)
            {
#line 163 "wave_scene_queries.lusl"
                return WaveQuery::Invalid;
            }
#line 164 "wave_scene_queries.lusl"
            if (intersection.IsHit == false)
            {
#line 165 "wave_scene_queries.lusl"
                continue;
            }
#line 166 "wave_scene_queries.lusl"
            if (mode == WaveRegionWalk::Probe)
            {
                inoutBounds.HasHit = true;
                return WaveQuery::Ready;
            }
            if (intersection.NearWorld < inoutBounds.NearestWorld)
            {
                inoutBounds.NearestWorld = intersection.NearWorld;
                inoutBounds.NearestFarWorld = intersection.FarWorld;
            }
            if (mode == WaveRegionWalk::Gather)
            {
                if (inoutRegion.TriangleCount == 256u)
                {
#line 179 "wave_scene_queries.lusl"
                    return WaveQuery::Capacity;
                }
#line 180 "wave_scene_queries.lusl"
                inoutRegion.Triangles[inoutRegion.TriangleCount] = triangleIndex;
                inoutRegion.TriangleCount++;
            }
        }
    }
    return WaveQuery::Ready;
}
#line 188 "wave_scene_queries.lusl"
[noinline]
WaveQuery TestWaveInteraction(SceneContext scene, EllipticalCone cone, out bool outHasHit)
{
#line 190 "wave_scene_queries.lusl"
    outHasHit = false;
    if (IsValidEllipticalCone(cone) == false)
    {
#line 192 "wave_scene_queries.lusl"
        return WaveQuery::Invalid;
    }
#line 193 "wave_scene_queries.lusl"
    WaveRegionBounds bounds = LudusWaveSceneQueriesInit1(cone.FarWorld, cone.FarWorld, false);
    WaveInteractionRegion unusedRegion = LudusWaveSceneQueriesZero4();
    WaveQuery status = WalkWaveRegion(scene, cone, WaveRegionWalk::Probe, bounds, unusedRegion);
    outHasHit = bounds.HasHit;
    return status;
}
#line 200 "wave_scene_queries.lusl"
[noinline]
WaveQuery FindWaveInteractionRegion(SceneContext scene, EllipticalCone cone, inout WaveInteractionRegion inoutRegion)
{
    if (IsValidEllipticalCone(cone) == false)
    {
#line 204 "wave_scene_queries.lusl"
        return WaveQuery::Invalid;
    }
#line 205 "wave_scene_queries.lusl"
    WaveInteractionRegion candidate = LudusWaveSceneQueriesZero4();
    candidate.Frustum = cone;
    WaveRegionBounds bounds = LudusWaveSceneQueriesInit1(cone.FarWorld, cone.FarWorld, false);
    WaveQuery status = WalkWaveRegion(scene, cone, WaveRegionWalk::Locate, bounds, candidate);
    if (status != WaveQuery::Ready)
    {
#line 210 "wave_scene_queries.lusl"
        return status;
    }
#line 211 "wave_scene_queries.lusl"
    candidate.Frustum.NearWorld = bounds.NearestWorld;
    float radiusWorld = cone.RadiusWorld + (cone.Slope * bounds.NearestWorld);
    candidate.Frustum.FarWorld = min(cone.FarWorld, bounds.NearestWorld + (2.0f * radiusWorld));
    if (radiusWorld == 0.0f)
    {
#line 215 "wave_scene_queries.lusl"
        candidate.Frustum.FarWorld = bounds.NearestFarWorld;
    }
#line 216 "wave_scene_queries.lusl"
    status = WalkWaveRegion(scene, candidate.Frustum, WaveRegionWalk::Gather, bounds, candidate);
    if (status != WaveQuery::Ready)
    {
#line 218 "wave_scene_queries.lusl"
        return status;
    }
    for (uint index = 1u; index < candidate.TriangleCount; index++)
    {
        uint triangleIndex = candidate.Triangles[index];
        uint position = index;
        while ((position > 0u) && (candidate.Triangles[position - 1u] > triangleIndex))
        {
            candidate.Triangles[position] = candidate.Triangles[position - 1u];
            position--;
        }
        candidate.Triangles[position] = triangleIndex;
    }
    inoutRegion = candidate;
    return WaveQuery::Ready;
}
// clang-format on
