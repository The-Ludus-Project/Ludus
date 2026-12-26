// Generated from scene_edge_hit.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Checked diffraction points on mesh edges (issue 3941). scene_shader.slang includes this file after
// wave_connection.slang and shares the UTD corner matching (FindUtdCorner, GetUtdCorner), the edge's hierarchy
// containment test (IsUtdEdgeInsideBounds) and its stack bound with FindWaveEdgeFacesOutsideRegion. The CPU twin is
// scene_edge_hit.h. docs/architecture/shared-scene-shader-contract.md, "Construct a checked edge", owns the contract.
// The graph instance that the packed triangle records, as SurfaceHit.InstanceIndex reports it.
// Whether the triangle's material is alpha masked, so that its coverage varies along the edge.
// Whether a hierarchy node's box or a triangle's bounds come within the neighborhood's radius of its center.
// Whether a triangle may come within the neighborhood's radius of its center. The distance's own rounding error grows
// with the triangle's extent and widens the radius, so a triangle that reaches the ball is never missed.
// Every triangle of `instance` with corners at beginWorld and endWorld, bit for bit in either order, through the
// geometry hierarchy (FindEdgeHitFaces in the CPU twin). Ready publishes one or two faces in traversal order and
// whether any other triangle, of any instance and alpha mode, comes within `neighborhood`; Unsupported means a third
// face, Capacity a full stack and Invalid a malformed hierarchy or triangle.
// MakeEdgeHitWithCost, which also reports whether a triangle other than the faces comes within the point's error bound
// plus lineErrorWorld metres of it. A negative lineErrorWorld skips that search and reports false.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
EdgeHit LudusSceneEdgeHitZero0()
{
    EdgeHit value;
    value.PositionWorld = float3(0.0f);
    value.PositionErrorWorld = float3(0.0f);
    value.Generation = uint2(0u);
    value.InstanceIndex = 0u;
    value.SeedTriangleIndex = 0u;
    value.BeginCorner = 0u;
    value.EndCorner = 0u;
    value.TriangleIndices = uint2(0u);
    value.FaceCount = 0u;
    value.IsValid = false;
    return value;
}
EdgeHitSearchCost LudusSceneEdgeHitZero1()
{
    EdgeHitSearchCost value;
    value.NodeVisits = 0u;
    value.StackPeak = 0u;
    return value;
}
#line 5 "scene_edge_hit.lusl"
static const uint SCENE_EDGE_HIT_REFERENCE_STACK_SIZE = 64u;
static const uint SCENE_EDGE_HIT_EDGE_FACES = 2u;
#line 85 "scene_edge_hit.lusl"
static const float SCENE_EDGE_HIT_ERROR_FACTOR = (16.0f * 5.9604644775390625e-8f) / (1.0f - (16.0f * 5.9604644775390625e-8f));
#line 92 "scene_edge_hit.lusl"
struct EdgeHit
{
#line 95 "scene_edge_hit.lusl"
    float3 PositionWorld;
#line 98 "scene_edge_hit.lusl"
    float3 PositionErrorWorld;
#line 100 "scene_edge_hit.lusl"
    uint2 Generation;
#line 102 "scene_edge_hit.lusl"
    uint InstanceIndex;
#line 104 "scene_edge_hit.lusl"
    uint SeedTriangleIndex;
    uint BeginCorner;
    uint EndCorner;
#line 108 "scene_edge_hit.lusl"
    uint2 TriangleIndices;
#line 110 "scene_edge_hit.lusl"
    uint FaceCount;
    bool IsValid;
};
#line 114 "scene_edge_hit.lusl"
struct EdgeHitSearchCost
{
#line 117 "scene_edge_hit.lusl"
    uint NodeVisits;
#line 119 "scene_edge_hit.lusl"
    uint StackPeak;
};
#line 123 "scene_edge_hit.lusl"
uint GetSceneEdgeHitInstance(uint triangleIndex)
{
    return asuint(SceneValue((triangleIndex * 16u) + 3u).w);
}
#line 128 "scene_edge_hit.lusl"
bool IsSceneEdgeHitFaceMasked(uint triangleIndex)
{
    return asuint(Surface(triangleIndex, 5u).z) != 0u;
}
#line 135 "scene_edge_hit.lusl"
WaveQuery CheckEdgeHitPlacement(float3 beginWorld, float3 endWorld, float3 pointWorld, out float3 outErrorWorld)
{
    outErrorWorld = float3(0.0f);
    float3 edgeWorld = endWorld - beginWorld;
    float3 offsetWorld = pointWorld - beginWorld;
    float lengthWorld = sqrt(dot(edgeWorld, edgeWorld));
    float alongWorld = dot(offsetWorld, edgeWorld) / lengthWorld;
    float3 residualWorld = offsetWorld - (edgeWorld * (alongWorld / lengthWorld));
    float3 coordinateErrorWorld = ((abs(beginWorld) + abs(endWorld)) + abs(pointWorld)) * SCENE_EDGE_HIT_ERROR_FACTOR;
    float uncertaintyWorld = length(coordinateErrorWorld);
    if ((((IsFiniteBits(lengthWorld) == false) || (IsFiniteBits(alongWorld) == false)) || (IsFiniteBits(residualWorld) == false)) || (IsFiniteBits(uncertaintyWorld) == false))
    {
#line 148 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
    if (((length(residualWorld) > uncertaintyWorld) || ((alongWorld + uncertaintyWorld) < 0.0f)) || ((alongWorld - uncertaintyWorld) > lengthWorld))
    {
#line 153 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
    if (((alongWorld - uncertaintyWorld) <= 0.0f) || ((alongWorld + uncertaintyWorld) >= lengthWorld))
    {
        return WaveQuery::Unsupported;
    }
    outErrorWorld = coordinateErrorWorld;
    return WaveQuery::Ready;
}
#line 164 "scene_edge_hit.lusl"
struct EdgeHitNeighborhood
{
    float3 CenterWorld;
    float RadiusWorld;
};
#line 170 "scene_edge_hit.lusl"
bool IsBoxNearEdgeHit(EdgeHitNeighborhood neighborhood, float3 minimumWorld, float3 maximumWorld)
{
    float3 gapWorld = max(minimumWorld - neighborhood.CenterWorld, neighborhood.CenterWorld - maximumWorld);
    return (neighborhood.RadiusWorld >= 0.0f) && (all(gapWorld <= float3(neighborhood.RadiusWorld)) == true);
}
#line 177 "scene_edge_hit.lusl"
bool IsTriangleNearEdgeHit(EdgeHitNeighborhood neighborhood, TriangleData candidate)
{
    float3 position0World = GetUtdCorner(candidate, 0u);
    float3 position1World = GetUtdCorner(candidate, 1u);
    float3 position2World = GetUtdCorner(candidate, 2u);
    if (IsBoxNearEdgeHit(neighborhood, min(position0World, min(position1World, position2World)), max(position0World, max(position1World, position2World))) == false)
    {
#line 186 "scene_edge_hit.lusl"
        return false;
    }
    float extentWorld = max(length(position0World - neighborhood.CenterWorld), max(length(position1World - neighborhood.CenterWorld), length(position2World - neighborhood.CenterWorld)));
#line 191 "scene_edge_hit.lusl"
    float distanceWorld = length(ComputeTriangleOffset(neighborhood.CenterWorld, position0World, position1World, position2World));
#line 193 "scene_edge_hit.lusl"
    return distanceWorld <= (neighborhood.RadiusWorld + (extentWorld * SCENE_EDGE_HIT_ERROR_FACTOR));
}
#line 199 "scene_edge_hit.lusl"
WaveQuery FindEdgeHitFaces(SceneContext scene, float3 beginWorld, float3 endWorld, uint instance, EdgeHitNeighborhood neighborhood, uint stackCapacity, inout EdgeHitSearchCost inoutCost, out uint2 outFaces, out uint outFaceCount, out bool outHasNeighbor)
{
#line 210 "scene_edge_hit.lusl"
    outFaces = uint2(SCENE_INVALID_INDEX);
    outFaceCount = 0u;
    outHasNeighbor = false;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    if (nodeCount == 0u)
    {
        return WaveQuery::Unsupported;
    }
    uint stack[64];
    uint stackCount = 1u;
    stack[0u] = 0u;
    inoutCost.StackPeak = 1u;
    while (stackCount > 0u)
    {
        stackCount--;
        uint nodeIndex = stack[stackCount];
#line 227 "scene_edge_hit.lusl"
        if (inoutCost.NodeVisits >= nodeCount)
        {
            return WaveQuery::Invalid;
        }
        inoutCost.NodeVisits++;
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if (node.IsValid == false)
        {
            return WaveQuery::Invalid;
        }
        if ((IsUtdEdgeInsideBounds(node.MinimumWorld, node.MaximumWorld, beginWorld, endWorld) == false) && (IsBoxNearEdgeHit(neighborhood, node.MinimumWorld, node.MaximumWorld) == false))
        {
#line 240 "scene_edge_hit.lusl"
            continue;
        }
        if (node.TriangleCount == 0u)
        {
            if ((stackCount + 2u) > stackCapacity)
            {
                return WaveQuery::Capacity;
            }
            stack[stackCount] = node.Right;
            stackCount++;
            stack[stackCount] = node.Left;
            stackCount++;
            inoutCost.StackPeak = max(inoutCost.StackPeak, stackCount);
            continue;
        }
        for (uint slot = 0u; slot < node.TriangleCount; slot++)
        {
            uint triangleIndex = GetGeometryHierarchyTriangle(scene, node.FirstTriangle + slot);
            TriangleData candidate = GetTriangle(scene, triangleIndex);
            if (candidate.IsValid == false)
            {
                return WaveQuery::Invalid;
            }
#line 264 "scene_edge_hit.lusl"
            if (((FindUtdCorner(candidate, beginWorld) == WAVE_UTD_NO_CORNER) || (FindUtdCorner(candidate, endWorld) == WAVE_UTD_NO_CORNER)) || (GetSceneEdgeHitInstance(triangleIndex) != instance))
            {
#line 268 "scene_edge_hit.lusl"
                if ((outHasNeighbor == false) && (IsTriangleNearEdgeHit(neighborhood, candidate) == true))
                {
                    outHasNeighbor = true;
                }
                continue;
            }
            if (outFaceCount == SCENE_EDGE_HIT_EDGE_FACES)
            {
                return WaveQuery::Unsupported;
            }
            outFaces[outFaceCount] = triangleIndex;
            outFaceCount++;
        }
    }
    return WaveQuery::Ready;
}
#line 286 "scene_edge_hit.lusl"
WaveQuery ResolveEdgeHit(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, float lineErrorWorld, uint stackCapacity, out EdgeHit outEdgeHit, out EdgeHitSearchCost outCost, out bool outHasNeighbor)
{
#line 297 "scene_edge_hit.lusl"
    outEdgeHit = LudusSceneEdgeHitZero0();
    outEdgeHit.TriangleIndices = uint2(SCENE_INVALID_INDEX);
    outCost = LudusSceneEdgeHitZero1();
    outHasNeighbor = false;
    if (((scene.Version != SCENE_INTERFACE_VERSION) || (stackCapacity == 0u)) || (stackCapacity > 64u))
    {
        return WaveQuery::Invalid;
    }
    if (IsSceneViewTriangleOnly(scene) == false)
    {
        return WaveQuery::Unsupported;
    }
    if ((((triangleIndex >= Counts.x) || (beginCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (endCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (beginCorner == endCorner))
    {
#line 312 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
    TriangleData seed = GetTriangle(scene, triangleIndex);
    if (seed.IsValid == false)
    {
        return WaveQuery::Invalid;
    }
    float3 beginWorld = GetUtdCorner(seed, beginCorner);
    float3 endWorld = GetUtdCorner(seed, endCorner);
    float3 seedOppositeWorld = GetUtdCorner(seed, (WAVE_UTD_CORNER_INDEX_SUM - beginCorner) - endCorner);
    UtdEdge edge;
    if (((((IsFiniteBits(beginWorld) == false) || (IsFiniteBits(endWorld) == false)) || (IsFiniteBits(seedOppositeWorld) == false)) || (IsFiniteBits(pointWorld) == false)) || (TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, seedOppositeWorld, 1u, edge) == false))
    {
#line 327 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
    float3 errorWorld;
    WaveQuery placement = CheckEdgeHitPlacement(beginWorld, endWorld, pointWorld, errorWorld);
    if (placement != WaveQuery::Ready)
    {
        return placement;
    }
    uint instance = GetSceneEdgeHitInstance(triangleIndex);
    EdgeHitNeighborhood neighborhood;
    neighborhood.CenterWorld = pointWorld;
    neighborhood.RadiusWorld = (lineErrorWorld < 0.0f) ? (-1.0f) : (length(errorWorld) + lineErrorWorld);
    uint2 faces;
    uint faceCount;
    WaveQuery search = FindEdgeHitFaces(scene, beginWorld, endWorld, instance, neighborhood, stackCapacity, outCost, faces, faceCount, outHasNeighbor);
#line 351 "scene_edge_hit.lusl"
    if (search != WaveQuery::Ready)
    {
        return search;
    }
#line 356 "scene_edge_hit.lusl"
    if ((faces.x != triangleIndex) && (faces.y != triangleIndex))
    {
        return WaveQuery::Invalid;
    }
    for (uint face = 0u; face < faceCount; face++)
    {
        if (IsSceneEdgeHitFaceMasked(faces[face]) == true)
        {
            return WaveQuery::Unsupported;
        }
    }
    if (faceCount == SCENE_EDGE_HIT_EDGE_FACES)
    {
        TriangleData other = GetTriangle(scene, (faces.x == triangleIndex) ? faces.y : faces.x);
        uint otherBegin = FindUtdCorner(other, beginWorld);
        uint otherEnd = FindUtdCorner(other, endWorld);
        float3 otherOppositeWorld = GetUtdCorner(other, (WAVE_UTD_CORNER_INDEX_SUM - otherBegin) - otherEnd);
        if ((IsFiniteBits(otherOppositeWorld) == false) || (TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, otherOppositeWorld, faceCount, edge) == false))
        {
#line 376 "scene_edge_hit.lusl"
            return WaveQuery::Invalid;
        }
#line 379 "scene_edge_hit.lusl"
        float cosine = dot(edge.FaceDirectionsWorld[0u], edge.FaceDirectionsWorld[1u]);
        if (((all(asuint(otherOppositeWorld) == asuint(seedOppositeWorld)) == true) || (cosine > (1.0f - 0.000001f))) || (cosine < (0.000001f - 1.0f)))
        {
#line 383 "scene_edge_hit.lusl"
            return WaveQuery::Unsupported;
        }
    }
    outEdgeHit.PositionWorld = pointWorld;
    outEdgeHit.PositionErrorWorld = errorWorld;
    outEdgeHit.Generation = scene.Generation;
    outEdgeHit.InstanceIndex = instance;
    outEdgeHit.SeedTriangleIndex = triangleIndex;
    outEdgeHit.BeginCorner = beginCorner;
    outEdgeHit.EndCorner = endCorner;
    outEdgeHit.TriangleIndices = (faceCount == 1u) ? uint2(faces.x, SCENE_INVALID_INDEX) : uint2(min(faces.x, faces.y), max(faces.x, faces.y));
#line 395 "scene_edge_hit.lusl"
    outEdgeHit.FaceCount = faceCount;
    outEdgeHit.IsValid = true;
    return WaveQuery::Ready;
}
#line 401 "scene_edge_hit.lusl"
WaveQuery MakeEdgeHitWithCost(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, uint stackCapacity, out EdgeHit outEdgeHit, out EdgeHitSearchCost outCost)
{
#line 410 "scene_edge_hit.lusl"
    bool hasUnusedNeighbor;
    return ResolveEdgeHit(scene, triangleIndex, beginCorner, endCorner, pointWorld, (-1.0f), stackCapacity, outEdgeHit, outCost, hasUnusedNeighbor);
}
#line 433 "scene_edge_hit.lusl"
WaveQuery MakeEdgeHit(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, out EdgeHit outEdgeHit)
{
#line 440 "scene_edge_hit.lusl"
    EdgeHitSearchCost unusedCost;
    return MakeEdgeHitWithCost(scene, triangleIndex, beginCorner, endCorner, pointWorld, 64u, outEdgeHit, unusedCost);
}
#line 453 "scene_edge_hit.lusl"
bool IsEdgeHitCurrent(SceneContext scene, EdgeHit edgeHit)
{
    if (((((((((scene.Version != SCENE_INTERFACE_VERSION) || (edgeHit.IsValid == false)) || (all(edgeHit.Generation == scene.Generation) == false)) || (edgeHit.FaceCount == 0u)) || (edgeHit.FaceCount > SCENE_EDGE_HIT_EDGE_FACES)) || (edgeHit.SeedTriangleIndex >= Counts.x)) || (edgeHit.BeginCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (edgeHit.EndCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (edgeHit.BeginCorner == edgeHit.EndCorner))
    {
#line 461 "scene_edge_hit.lusl"
        return false;
    }
    bool isKnifeEdge = edgeHit.FaceCount == 1u;
    uint2 faces = edgeHit.TriangleIndices;
    if ((((faces.x >= Counts.x) || ((isKnifeEdge == true) && (faces.y != SCENE_INVALID_INDEX))) || ((isKnifeEdge == false) && ((faces.y >= Counts.x) || (faces.x >= faces.y)))) || ((faces.x != edgeHit.SeedTriangleIndex) && (faces.y != edgeHit.SeedTriangleIndex)))
    {
#line 469 "scene_edge_hit.lusl"
        return false;
    }
    TriangleData seed = GetTriangle(scene, edgeHit.SeedTriangleIndex);
    float3 beginWorld = GetUtdCorner(seed, edgeHit.BeginCorner);
    float3 endWorld = GetUtdCorner(seed, edgeHit.EndCorner);
    for (uint face = 0u; face < edgeHit.FaceCount; face++)
    {
        TriangleData triangle = GetTriangle(scene, faces[face]);
        if (((GetSceneEdgeHitInstance(faces[face]) != edgeHit.InstanceIndex) || (FindUtdCorner(triangle, beginWorld) == WAVE_UTD_NO_CORNER)) || (FindUtdCorner(triangle, endWorld) == WAVE_UTD_NO_CORNER))
        {
#line 481 "scene_edge_hit.lusl"
            return false;
        }
    }
    return true;
}
// clang-format on
