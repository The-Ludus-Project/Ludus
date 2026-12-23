// Generated from ray_bvh_traversal.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Float32 traversal of the renderer's packed binned-SAH BVH, shared by the GPU-compute
// RT1 reference kernel and render-graph ComputeBvh ray passes. It ports the CPU oracle's
// TraceReferenceOracle (reference_scene.cpp) node and leaf order, near-child-first stack,
// inclusive far endpoint and lowest-triangle tie rule; see renderer-systems.md for the
// float32 departures from that float64 oracle.
// Thanks to Sven Woop, Carsten Benthin and Ingo Wald, "Watertight Ray/Triangle
// Intersection", JCGT 2(1), 2013, section 3,
// https://jcgt.org/published/0002/01/05/paper.pdf, for the permuted/sheared edge
// test; this port omits the paper's float64 fallback for exactly-zero edges.
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based
// Rendering", 3rd edition, section 3.9.2, "Conservative Ray-Bounds Intersections",
// https://pbr-book.org/3ed-2018/Shapes/Managing_Rounding_Error, for widening the
// float32 slab exit by 1 + 2 * gamma(3).
//
// The including kernel supplies what ray_bvh_nodes.slang reads (SceneValue, Offsets and Counts) and
// IsBvhCandidateAccepted, its material opacity test for a candidate triangle.
// The sheared 2D edge function first.x * second.y - first.y * second.x. Watertightness needs the
// two triangles sharing an edge to compute exactly negated values. Ordinary float arithmetic
// gives that, but Ludus compiles Metal with fast math, which may fuse either product into a
// multiply-add and break the antisymmetry, so rays through a shared edge miss both triangles.
// Evaluating in a canonical vertex order makes both triangles compute the same expression;
// without fusion the result is bit-identical to the direct evaluation.
bool IsBvhCandidateAccepted(uint triangle, float2 barycentric);
#include "ray_bvh_nodes.slang"
#include "ray_bvh_box.slang"
#line 3 "ray_bvh_traversal.lusl"
static const uint TRAVERSAL_REFERENCE_STACK_SIZE = 64u;
#line 60 "ray_bvh_traversal.lusl"
struct BvhHit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
    bool HasExceededStack;
};
#line 73 "ray_bvh_traversal.lusl"
float ComputeBvhEdgeFunction(float2 first, float2 second)
{
    bool isSwapped = (first.x > second.x) || ((first.x == second.x) && (first.y > second.y));
    float2 low = (isSwapped == true) ? second : first;
    float2 high = (isSwapped == true) ? first : second;
    float value = (low.x * high.y) - (low.y * high.x);
    return (isSwapped == true) ? (-value) : value;
}
bool IntersectBvhTriangle(uint triangle, BvhRay ray, float limitWorld, out float outDistanceWorld, out float2 outBarycentric)
{
#line 87 "ray_bvh_traversal.lusl"
    outDistanceWorld = 0.0f;
    outBarycentric = float2(0.0f);
    uint z = 0u;
    for (uint axis = 1u; axis < 3u; axis++)
    {
        if (abs(ray.DirectionWorld[axis]) > abs(ray.DirectionWorld[z]))
        {
#line 93 "ray_bvh_traversal.lusl"
            z = axis;
        }
    }
#line 95 "ray_bvh_traversal.lusl"
    uint x = (z + 1u) % 3u;
    uint y = (x + 1u) % 3u;
    if (ray.DirectionWorld[z] < 0.0f)
    {
        uint swapped = x;
        x = y;
        y = swapped;
    }
    float shearX = ray.DirectionWorld[x] / ray.DirectionWorld[z];
    float shearY = ray.DirectionWorld[y] / ray.DirectionWorld[z];
    float shearZ = 1.0f / ray.DirectionWorld[z];
    float3 px;
    float3 py;
    float3 pz;
    float3 firstWorld = SceneValue(triangle * 16u).xyz;
    bool3 isConstant = bool3(true);
    for (uint corner = 0u; corner < 3u; corner++)
    {
        float3 positionWorld = SceneValue((triangle * 16u) + corner).xyz;
        isConstant.x = (isConstant.x == true) && (positionWorld.x == firstWorld.x);
        isConstant.y = (isConstant.y == true) && (positionWorld.y == firstWorld.y);
        isConstant.z = (isConstant.z == true) && (positionWorld.z == firstWorld.z);
        float dz = positionWorld[z] - ray.OriginWorld[z];
        px[corner] = (positionWorld[x] - ray.OriginWorld[x]) - (shearX * dz);
        py[corner] = (positionWorld[y] - ray.OriginWorld[y]) - (shearY * dz);
        pz[corner] = dz * shearZ;
    }
    float3 edge = float3(ComputeBvhEdgeFunction(float2(px[2u], py[2u]), float2(px[1u], py[1u])), ComputeBvhEdgeFunction(float2(px[0u], py[0u]), float2(px[2u], py[2u])), ComputeBvhEdgeFunction(float2(px[1u], py[1u]), float2(px[0u], py[0u])));
#line 125 "ray_bvh_traversal.lusl"
    if ((any(edge < float3(0.0f)) == true) && (any(edge > float3(0.0f)) == true))
    {
#line 126 "ray_bvh_traversal.lusl"
        return false;
    }
#line 127 "ray_bvh_traversal.lusl"
    float determinant = (edge.x + edge.y) + edge.z;
    if (determinant == 0.0f)
    {
#line 129 "ray_bvh_traversal.lusl"
        return false;
    }
#line 132 "ray_bvh_traversal.lusl"
    float hitDistanceWorld = dot(edge, pz) / determinant;
    if (any(isConstant) == true)
    {
        uint axis = (isConstant.x == true) ? 0u : ((isConstant.y == true) ? 1u : 2u);
        if (ray.DirectionWorld[axis] == 0.0f)
        {
#line 137 "ray_bvh_traversal.lusl"
            return false;
        }
#line 138 "ray_bvh_traversal.lusl"
        hitDistanceWorld = (firstWorld[axis] - ray.OriginWorld[axis]) / ray.DirectionWorld[axis];
    }
    if ((hitDistanceWorld < ray.MinimumDistanceWorld) || (hitDistanceWorld > limitWorld))
    {
#line 141 "ray_bvh_traversal.lusl"
        return false;
    }
#line 142 "ray_bvh_traversal.lusl"
    outDistanceWorld = hitDistanceWorld;
#line 147 "ray_bvh_traversal.lusl"
    float second = saturate(edge.y / determinant);
    float third = min(saturate(edge.z / determinant), 1.0f - second);
    outBarycentric = float2(second, third);
    return true;
}
#line 153 "ray_bvh_traversal.lusl"
interface IBvhTieOrder
{
#line 157 "ray_bvh_traversal.lusl"
    bool IsBefore(uint candidate, uint chosen);
};
#line 160 "ray_bvh_traversal.lusl"
struct BvhPackedTieOrder : IBvhTieOrder
{
    bool IsBefore(uint candidate, uint chosen)
    {
        return candidate < chosen;
    }
};
#line 170 "ray_bvh_traversal.lusl"
BvhHit TraceBvhInTieOrder<Order : IBvhTieOrder>(BvhRay ray, bool isVisibility, uint2 excludedTriangles, Order order)
{
    BvhHit result;
    result.Triangle = 4294967295u;
    result.DistanceWorld = 0.0f;
    result.Barycentric = float2(0.0f);
    result.HasExceededStack = false;
    if (Counts.y == 0u)
    {
#line 178 "ray_bvh_traversal.lusl"
        return result;
    }
#line 179 "ray_bvh_traversal.lusl"
    uint stack[64];
    stack[0u] = 0u;
    uint pending = 1u;
    float closestWorld = ray.MaximumDistanceWorld;
    uint chosen = 4294967295u;
    while (pending != 0u)
    {
        pending--;
        BvhNode node = LoadBvhNode(stack[pending]);
        if (IntersectBvhBox(ray, node.MinimumWorld, node.MaximumWorld, closestWorld) == false)
        {
#line 189 "ray_bvh_traversal.lusl"
            continue;
        }
#line 190 "ray_bvh_traversal.lusl"
        if (node.Count == 0u)
        {
            if (pending > BVH_MAXIMUM_PENDING)
            {
                result.HasExceededStack = true;
                return result;
            }
#line 198 "ray_bvh_traversal.lusl"
            bool isReversed = ray.DirectionWorld[node.SplitAxis] < 0.0f;
            stack[pending] = (isReversed == true) ? node.Left : node.Right;
            stack[pending + 1u] = (isReversed == true) ? node.Right : node.Left;
            pending += 2u;
            continue;
        }
        for (uint slot = node.First; slot < (node.First + node.Count); slot++)
        {
            uint triangle = GetBvhLeafTriangle(slot);
            if (any(uint2(triangle) == excludedTriangles) == true)
            {
#line 208 "ray_bvh_traversal.lusl"
                continue;
            }
#line 209 "ray_bvh_traversal.lusl"
            float distanceWorld;
            float2 barycentric;
            if ((IntersectBvhTriangle(triangle, ray, closestWorld, distanceWorld, barycentric) == false) || ((distanceWorld == closestWorld) && (order.IsBefore(triangle, chosen) == false)))
            {
                continue;
            }
#line 214 "ray_bvh_traversal.lusl"
            if (IsBvhCandidateAccepted(triangle, barycentric) == false)
            {
#line 215 "ray_bvh_traversal.lusl"
                continue;
            }
#line 216 "ray_bvh_traversal.lusl"
            closestWorld = distanceWorld;
            chosen = triangle;
            result.Triangle = triangle;
            result.DistanceWorld = distanceWorld;
            result.Barycentric = barycentric;
            if (isVisibility == true)
            {
#line 222 "ray_bvh_traversal.lusl"
                return result;
            }
        }
    }
#line 225 "ray_bvh_traversal.lusl"
    return result;
}
#line 232 "ray_bvh_traversal.lusl"
BvhHit TraceBvh(BvhRay ray, bool isVisibility, uint2 excludedTriangles)
{
    BvhPackedTieOrder order;
    return TraceBvhInTieOrder<BvhPackedTieOrder>(ray, isVisibility, excludedTriangles, order);
}
#line 238 "ray_bvh_traversal.lusl"
BvhHit TraceBvh(BvhRay ray, bool isVisibility)
{
    return TraceBvh(ray, isVisibility, uint2(4294967295u));
}
// clang-format on
