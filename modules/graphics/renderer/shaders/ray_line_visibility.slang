// Generated from ray_line_visibility.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Private line visibility traversal behind FindVisibleLineIntervals (scene_shader.slang), which owns
// the public types, budgets, input validation and failure latching.
//
// Thanks to Niels Billen and Philip Dutre, "Line Sampling for Direct Illumination", Computer Graphics
// Forum 35(4) (EGSR 2016), pp. 93-102, https://doi.org/10/f84z2h , section 4: the visible parts of a
// line are found by intersecting the shadow triangle spanned by the receiver and the line with every
// occluder, then taking the complement of the occluded intervals. Restated here for the packed World
// triangles, in the shadow triangle's (alpha, beta) coordinates so that one clip region serves every
// occluder (point-line design D2).
// Thanks to Katherine Salesin and Wojciech Jarosz, "Combining Point and Line Samples for Direct
// Illumination", Computer Graphics Forum 38(4) (EGSR 2019), pp. 159-169,
// https://doi.org/10.1111/cgf.13779 : their line strategies consume these visible intervals.
// Departures (design section 2 and D2-D5): intervals are bounded by LINE_CLIP_CAPACITY and
// overflow fails instead of approximating; occluded intervals closer than
// SCENE_LINE_INTERVAL_MERGE_TOLERANCE merge; each occluder edge is intersected from its
// lexicographically smaller endpoint, so triangles sharing an edge compute a bitwise-identical point
// and leave no crack; alpha-tested triangles are reported through HasMaskedOccluders instead of
// clipped; and traversal runs on the GPU, over the renderer's packed BVH or, for comparison, as a
// linear scan of the packed triangles (design D5).
// Thanks to Tomas Akenine-Moller, "Fast 3D Triangle-Box Overlap Testing", Journal of Graphics Tools
// 6(1), 2001, pp. 29-33, https://doi.org/10.1080/10867651.2001.10487535 , for the separating-axis
// node test against the shadow triangle: the box axes, the triangle normal and the nine edge cross
// products. Departure: the box grows by a rounding margin so that the test stays conservative for
// the float clip below (D5).
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "ray_bvh_nodes.slang"
#include "ray_triangle_loop.slang"
#line 3 "ray_line_visibility.lusl"
static const uint RAY_LINE_VISIBILITY_REFERENCE_STACK_SIZE = 64u;
static const uint LINE_CLIP_CAPACITY = 32u;
#line 72 "ray_line_visibility.lusl"
static const float LINE_BVH_MARGIN_ULPS = 64.0f;
static const float LINE_BVH_UNIT_ROUNDOFF = 5.96046448e-8f;
#line 76 "ray_line_visibility.lusl"
bool IsLineVertexLess(float3 a, float3 b)
{
    if (a.x != b.x)
    {
#line 79 "ray_line_visibility.lusl"
        return a.x < b.x;
    }
#line 80 "ray_line_visibility.lusl"
    if (a.y != b.y)
    {
#line 81 "ray_line_visibility.lusl"
        return a.y < b.y;
    }
#line 82 "ray_line_visibility.lusl"
    return a.z < b.z;
}
#line 87 "ray_line_visibility.lusl"
float3 IntersectLineShadowEdge(float3 aWorld, float aDistance, float3 bWorld, float bDistance)
{
    if (IsLineVertexLess(bWorld, aWorld) == true)
    {
#line 90 "ray_line_visibility.lusl"
        return bWorld + ((aWorld - bWorld) * (bDistance / (bDistance - aDistance)));
    }
#line 91 "ray_line_visibility.lusl"
    return aWorld + ((bWorld - aWorld) * (aDistance / (aDistance - bDistance)));
}
#line 95 "ray_line_visibility.lusl"
float2 GetLineShadowCoordinates(float3 offsetWorld, float3 edgeAWorld, float3 edgeBWorld, float3 planeNormalWorld)
{
    float normalLengthSquared = dot(planeNormalWorld, planeNormalWorld);
    return float2(dot(cross(offsetWorld, edgeBWorld), planeNormalWorld), dot(cross(edgeAWorld, offsetWorld), planeNormalWorld)) / normalLengthSquared;
}
#line 107 "ray_line_visibility.lusl"
bool ClipLineOccluder(float3 apexWorld, float3 edgeAWorld, float3 edgeBWorld, float3 planeNormalWorld, float3 position0World, float3 position1World, float3 position2World, out float2 outInterval)
{
#line 116 "ray_line_visibility.lusl"
    outInterval = float2(0.0f, 0.0f);
    float distance0 = dot(planeNormalWorld, position0World - apexWorld);
    float distance1 = dot(planeNormalWorld, position1World - apexWorld);
    float distance2 = dot(planeNormalWorld, position2World - apexWorld);
    if ((((distance0 > 0.0f) && (distance1 > 0.0f)) && (distance2 > 0.0f)) || (((distance0 < 0.0f) && (distance1 < 0.0f)) && (distance2 < 0.0f)))
    {
#line 121 "ray_line_visibility.lusl"
        return false;
    }
#line 122 "ray_line_visibility.lusl"
    float edgeLengthWorld = max(length(position1World - position0World), max(length(position2World - position1World), length(position0World - position2World)));
#line 124 "ray_line_visibility.lusl"
    float coplanarDistance = (TRIANGLE_PARALLEL_COSINE_TOLERANCE * length(planeNormalWorld)) * edgeLengthWorld;
    if (((abs(distance0) <= coplanarDistance) && (abs(distance1) <= coplanarDistance)) && (abs(distance2) <= coplanarDistance))
    {
#line 126 "ray_line_visibility.lusl"
        return false;
    }
    uint CROSSING_POINTS = 2u;
    float3 pointsWorld[2];
    uint count = 0u;
    if (distance0 == 0.0f)
    {
        pointsWorld[count] = position0World;
        count++;
    }
    if ((distance1 == 0.0f) && (count < 2u))
    {
        pointsWorld[count] = position1World;
        count++;
    }
    if ((distance2 == 0.0f) && (count < 2u))
    {
        pointsWorld[count] = position2World;
        count++;
    }
    if (((distance0 * distance1) < 0.0f) && (count < 2u))
    {
        pointsWorld[count] = IntersectLineShadowEdge(position0World, distance0, position1World, distance1);
        count++;
    }
    if (((distance1 * distance2) < 0.0f) && (count < 2u))
    {
        pointsWorld[count] = IntersectLineShadowEdge(position1World, distance1, position2World, distance2);
        count++;
    }
    if (((distance2 * distance0) < 0.0f) && (count < 2u))
    {
        pointsWorld[count] = IntersectLineShadowEdge(position2World, distance2, position0World, distance0);
        count++;
    }
    if (count < 2u)
    {
#line 162 "ray_line_visibility.lusl"
        return false;
    }
#line 163 "ray_line_visibility.lusl"
    float2 coordinates0 = GetLineShadowCoordinates(pointsWorld[0u] - apexWorld, edgeAWorld, edgeBWorld, planeNormalWorld);
#line 165 "ray_line_visibility.lusl"
    float2 coordinates1 = GetLineShadowCoordinates(pointsWorld[1u] - apexWorld, edgeAWorld, edgeBWorld, planeNormalWorld);
#line 170 "ray_line_visibility.lusl"
    float4 bounds0 = float4(coordinates0, coordinates0.x + coordinates0.y, (1.0f - coordinates0.x) - coordinates0.y);
    float4 bounds1 = float4(coordinates1, coordinates1.x + coordinates1.y, (1.0f - coordinates1.x) - coordinates1.y);
    float minimumFraction = 0.0f;
    float maximumFraction = 1.0f;
    for (uint k = 0u; k < 4u; k++)
    {
        if ((bounds0[k] < 0.0f) && (bounds1[k] < 0.0f))
        {
#line 177 "ray_line_visibility.lusl"
            return false;
        }
#line 178 "ray_line_visibility.lusl"
        if (bounds0[k] < 0.0f)
        {
#line 179 "ray_line_visibility.lusl"
            minimumFraction = max(minimumFraction, bounds0[k] / (bounds0[k] - bounds1[k]));
        }
        else
        {
#line 180 "ray_line_visibility.lusl"
            if (bounds1[k] < 0.0f)
            {
#line 181 "ray_line_visibility.lusl"
                maximumFraction = min(maximumFraction, bounds0[k] / (bounds0[k] - bounds1[k]));
            }
        }
    }
#line 183 "ray_line_visibility.lusl"
    if (minimumFraction >= maximumFraction)
    {
#line 184 "ray_line_visibility.lusl"
        return false;
    }
#line 185 "ray_line_visibility.lusl"
    float2 nearCoordinates = lerp(coordinates0, coordinates1, minimumFraction);
    float2 farCoordinates = lerp(coordinates0, coordinates1, maximumFraction);
    float nearFraction = nearCoordinates.x + nearCoordinates.y;
    float farFraction = farCoordinates.x + farCoordinates.y;
#line 190 "ray_line_visibility.lusl"
    if ((nearFraction <= 0.0f) || (farFraction <= 0.0f))
    {
#line 191 "ray_line_visibility.lusl"
        return false;
    }
    float nearParameter = saturate(nearCoordinates.y / nearFraction);
    float farParameter = saturate(farCoordinates.y / farFraction);
    outInterval = float2(min(nearParameter, farParameter), max(nearParameter, farParameter));
    return outInterval.y > outInterval.x;
}
#line 202 "ray_line_visibility.lusl"
bool InsertLineOccludedInterval(inout float2 inoutOccluded[32], inout uint inoutCount, float2 interval)
{
#line 206 "ray_line_visibility.lusl"
    uint first = 0u;
    while ((first < inoutCount) && ((inoutOccluded[first].y + SCENE_LINE_INTERVAL_MERGE_TOLERANCE) < interval.x))
    {
#line 208 "ray_line_visibility.lusl"
        first++;
    }
#line 209 "ray_line_visibility.lusl"
    uint last = first;
    while ((last < inoutCount) && ((inoutOccluded[last].x - SCENE_LINE_INTERVAL_MERGE_TOLERANCE) <= interval.y))
    {
#line 211 "ray_line_visibility.lusl"
        last++;
    }
#line 212 "ray_line_visibility.lusl"
    if (last == first)
    {
        if ((inoutCount + 1u) > 31u)
        {
#line 215 "ray_line_visibility.lusl"
            return false;
        }
#line 216 "ray_line_visibility.lusl"
        for (uint i = inoutCount; i > first; i--)
        {
#line 217 "ray_line_visibility.lusl"
            inoutOccluded[i] = inoutOccluded[i - 1u];
        }
#line 218 "ray_line_visibility.lusl"
        inoutOccluded[first] = interval;
        inoutCount += 1u;
        return true;
    }
#line 223 "ray_line_visibility.lusl"
    inoutOccluded[first] = float2(min(interval.x, inoutOccluded[first].x), max(interval.y, inoutOccluded[last - 1u].y));
    uint removed = (last - first) - 1u;
    if (removed > 0u)
    {
        for (uint i = last; i < inoutCount; i++)
        {
#line 228 "ray_line_visibility.lusl"
            inoutOccluded[i - removed] = inoutOccluded[i];
        }
#line 229 "ray_line_visibility.lusl"
        inoutCount -= removed;
    }
    return true;
}
#line 236 "ray_line_visibility.lusl"
bool IsLineShadowSeparated(float3 axis, float3 vertex0, float3 vertex1, float3 vertex2, float3 halfExtentWorld)
{
    float projection0 = dot(axis, vertex0);
    float projection1 = dot(axis, vertex1);
    float projection2 = dot(axis, vertex2);
    float radius = dot(abs(axis), halfExtentWorld);
    return (min(projection0, min(projection1, projection2)) > radius) || (max(projection0, max(projection1, projection2)) < (-radius));
}
#line 247 "ray_line_visibility.lusl"
bool IsLineShadowSeparatedByEdge(float3 edgeWorld, float3 vertex0, float3 vertex1, float3 vertex2, float3 halfExtentWorld)
{
#line 253 "ray_line_visibility.lusl"
    for (uint axis = 0u; axis < 3u; axis++)
    {
        float3 unit = float3(0.0f, 0.0f, 0.0f);
        unit[axis] = 1.0f;
        if (IsLineShadowSeparated(cross(unit, edgeWorld), vertex0, vertex1, vertex2, halfExtentWorld) == true)
        {
#line 258 "ray_line_visibility.lusl"
            return true;
        }
    }
#line 260 "ray_line_visibility.lusl"
    return false;
}
#line 267 "ray_line_visibility.lusl"
bool OverlapsLineShadowBox(float3 apexWorld, float3 startWorld, float3 endWorld, float3 planeNormalWorld, float queryScaleWorld, float marginScale, float3 minimumWorld, float3 maximumWorld)
{
#line 276 "ray_line_visibility.lusl"
    if (any(minimumWorld > maximumWorld) == true)
    {
#line 277 "ray_line_visibility.lusl"
        return false;
    }
#line 278 "ray_line_visibility.lusl"
    float3 centerWorld = (minimumWorld + maximumWorld) * 0.5f;
    float3 boxScaleWorld = max(abs(minimumWorld), abs(maximumWorld));
    float scaleWorld = max(queryScaleWorld, max(boxScaleWorld.x, max(boxScaleWorld.y, boxScaleWorld.z)));
    float3 halfExtentWorld = ((maximumWorld - minimumWorld) * 0.5f) + (marginScale * scaleWorld);
    float3 vertex0 = apexWorld - centerWorld;
    float3 vertex1 = startWorld - centerWorld;
    float3 vertex2 = endWorld - centerWorld;
#line 286 "ray_line_visibility.lusl"
    if ((any(min(vertex0, min(vertex1, vertex2)) > halfExtentWorld) == true) || (any(max(vertex0, max(vertex1, vertex2)) < (-halfExtentWorld)) == true))
    {
        return false;
    }
#line 289 "ray_line_visibility.lusl"
    if (IsLineShadowSeparated(planeNormalWorld, vertex0, vertex1, vertex2, halfExtentWorld) == true)
    {
#line 290 "ray_line_visibility.lusl"
        return false;
    }
#line 291 "ray_line_visibility.lusl"
    return ((IsLineShadowSeparatedByEdge(vertex1 - vertex0, vertex0, vertex1, vertex2, halfExtentWorld) == false) && (IsLineShadowSeparatedByEdge(vertex2 - vertex1, vertex0, vertex1, vertex2, halfExtentWorld) == false)) && (IsLineShadowSeparatedByEdge(vertex0 - vertex2, vertex0, vertex1, vertex2, halfExtentWorld) == false);
}
#line 297 "ray_line_visibility.lusl"
static const uint LINE_CANDIDATE_NONE = 0u;
static const uint LINE_CANDIDATE_OCCLUDER = 1u;
static const uint LINE_CANDIDATE_MASKED = 2u;
static const uint LINE_CANDIDATE_FAILED = 3u;
#line 305 "ray_line_visibility.lusl"
uint ClipLineCandidate(uint triangle, float3 apexWorld, float3 edgeAWorld, float3 edgeBWorld, float3 planeNormalWorld, bool isOpaqueScene, out float2 outInterval)
{
#line 313 "ray_line_visibility.lusl"
    uint firstWord = triangle * 16u;
    if (ClipLineOccluder(apexWorld, edgeAWorld, edgeBWorld, planeNormalWorld, SceneValue(firstWord).xyz, SceneValue(firstWord + 1u).xyz, SceneValue(firstWord + 2u).xyz, outInterval) == false)
    {
#line 322 "ray_line_visibility.lusl"
        return LINE_CANDIDATE_NONE;
    }
#line 323 "ray_line_visibility.lusl"
    if (IsFiniteBits(outInterval) == false)
    {
#line 324 "ray_line_visibility.lusl"
        return LINE_CANDIDATE_FAILED;
    }
    if ((isOpaqueScene == false) && (asuint(Surface(triangle, 5u).z) != 0u))
    {
#line 327 "ray_line_visibility.lusl"
        return LINE_CANDIDATE_MASKED;
    }
#line 328 "ray_line_visibility.lusl"
    return LINE_CANDIDATE_OCCLUDER;
}
#line 333 "ray_line_visibility.lusl"
bool IsLineFullyOccluded(float2 firstOccluded, uint occludedCount)
{
    return ((occludedCount == 1u) && (firstOccluded.x <= SCENE_LINE_INTERVAL_MERGE_TOLERANCE)) && ((1.0f - firstOccluded.y) <= SCENE_LINE_INTERVAL_MERGE_TOLERANCE);
}
#line 352 "ray_line_visibility.lusl"
bool TraceLineVisibility(float3 apexWorld, float3 startWorld, float3 endWorld, uint receiverTriangle, uint segmentTriangle, out LineVisibility outVisibility, out bool outIsOccluded)
{
#line 360 "ray_line_visibility.lusl"
    ClearLineVisibility(outVisibility);
    outIsOccluded = false;
    float3 edgeAWorld = startWorld - apexWorld;
    float3 edgeBWorld = endWorld - apexWorld;
    float3 planeNormalWorld = cross(edgeAWorld, edgeBWorld);
    uint occludedCount = 0u;
    bool hasMaskedOccluders = false;
    bool isFullyOccluded = false;
    bool isOpaqueScene = (Sampling.z & 8u) != 0u;
#if defined(LUDUS_SCENE_LINE_TRIANGLE_LOOP)
#line 383 "ray_line_visibility.lusl"
    uint pending = 1u;
#else
#line 370 "ray_line_visibility.lusl"
    if ((Counts.y == 0u) && (Counts.x != 0u))
    {
#line 371 "ray_line_visibility.lusl"
        return false;
    }
#line 374 "ray_line_visibility.lusl"
    float sine = length(planeNormalWorld) / (length(edgeAWorld) * length(edgeBWorld));
    float marginScale = (LINE_BVH_MARGIN_ULPS * LINE_BVH_UNIT_ROUNDOFF) / sine;
    float3 queryScaleWorld = max(abs(apexWorld), max(abs(startWorld), abs(endWorld)));
    float queryScale = max(queryScaleWorld.x, max(queryScaleWorld.y, queryScaleWorld.z));
    uint stack[64];
    stack[0u] = 0u;
    uint pending = (Counts.y == 0u) ? 0u : 1u;
#endif
#line 385 "ray_line_visibility.lusl"
    while ((pending != 0u) && (isFullyOccluded == false))
    {
        pending--;
#if defined(LUDUS_SCENE_LINE_TRIANGLE_LOOP)
#line 411 "ray_line_visibility.lusl"
        uint firstSlot = 0u;
        uint endSlot = Counts.x;
#else
#line 389 "ray_line_visibility.lusl"
        BvhNode node = LoadBvhNode(stack[pending]);
        if (OverlapsLineShadowBox(apexWorld, startWorld, endWorld, planeNormalWorld, queryScale, marginScale, node.MinimumWorld, node.MaximumWorld) == false)
        {
#line 398 "ray_line_visibility.lusl"
            continue;
        }
#line 399 "ray_line_visibility.lusl"
        if (node.Count == 0u)
        {
            if (pending > BVH_MAXIMUM_PENDING)
            {
#line 402 "ray_line_visibility.lusl"
                return false;
            }
#line 403 "ray_line_visibility.lusl"
            stack[pending] = node.Right;
            stack[pending + 1u] = node.Left;
            pending += 2u;
            continue;
        }
        uint firstSlot = node.First;
        uint endSlot = node.First + node.Count;
#endif
#line 414 "ray_line_visibility.lusl"
        for (uint slot = firstSlot; (slot < endSlot) && (isFullyOccluded == false); slot++)
        {
#if defined(LUDUS_SCENE_LINE_TRIANGLE_LOOP)
#line 419 "ray_line_visibility.lusl"
            uint triangle = slot;
#else
#line 417 "ray_line_visibility.lusl"
            uint triangle = GetBvhLeafTriangle(slot);
#endif
#line 421 "ray_line_visibility.lusl"
            if ((triangle == receiverTriangle) || (triangle == segmentTriangle))
            {
#line 422 "ray_line_visibility.lusl"
                continue;
            }
#line 423 "ray_line_visibility.lusl"
            float2 interval;
            uint candidate = ClipLineCandidate(triangle, apexWorld, edgeAWorld, edgeBWorld, planeNormalWorld, isOpaqueScene, interval);
#line 431 "ray_line_visibility.lusl"
            if (candidate == LINE_CANDIDATE_FAILED)
            {
#line 432 "ray_line_visibility.lusl"
                return false;
            }
#line 433 "ray_line_visibility.lusl"
            if (candidate == LINE_CANDIDATE_MASKED)
            {
#line 434 "ray_line_visibility.lusl"
                hasMaskedOccluders = true;
            }
#line 435 "ray_line_visibility.lusl"
            if (candidate != LINE_CANDIDATE_OCCLUDER)
            {
#line 436 "ray_line_visibility.lusl"
                continue;
            }
#line 437 "ray_line_visibility.lusl"
            if (InsertLineOccludedInterval(outVisibility.Intervals, occludedCount, interval) == false)
            {
#line 438 "ray_line_visibility.lusl"
                return false;
            }
#line 439 "ray_line_visibility.lusl"
            isFullyOccluded = IsLineFullyOccluded(outVisibility.Intervals[0u], occludedCount);
        }
    }
#line 444 "ray_line_visibility.lusl"
    for (uint gap = occludedCount + 1u; gap > 0u; gap--)
    {
        uint k = gap - 1u;
        float start = (k == 0u) ? 0.0f : outVisibility.Intervals[k - 1u].y;
        float end = (k == occludedCount) ? 1.0f : outVisibility.Intervals[k].x;
        outVisibility.Intervals[k] = float2(start, end);
    }
#line 452 "ray_line_visibility.lusl"
    uint visibleCount = 0u;
    for (uint k = 0u; k <= occludedCount; k++)
    {
        float2 gap = outVisibility.Intervals[k];
        outVisibility.Intervals[k] = float2(0.0f, 0.0f);
        if ((gap.y - gap.x) > SCENE_LINE_INTERVAL_MERGE_TOLERANCE)
        {
            outVisibility.Intervals[visibleCount] = gap;
            visibleCount += 1u;
        }
    }
    outVisibility.IntervalCount = visibleCount;
#line 466 "ray_line_visibility.lusl"
    outVisibility.HasMaskedOccluders = (hasMaskedOccluders == true) && (visibleCount > 0u);
    outIsOccluded = occludedCount > 0u;
    return true;
}
// clang-format on
