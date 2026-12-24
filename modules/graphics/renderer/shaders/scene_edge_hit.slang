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
        return WaveQuery::Invalid;
    }
#line 148 "scene_edge_hit.lusl"
    if (((length(residualWorld) > uncertaintyWorld) || ((alongWorld + uncertaintyWorld) < 0.0f)) || ((alongWorld - uncertaintyWorld) > lengthWorld))
    {
        return WaveQuery::Invalid;
    }
#line 151 "scene_edge_hit.lusl"
    if (((alongWorld - uncertaintyWorld) <= 0.0f) || ((alongWorld + uncertaintyWorld) >= lengthWorld))
    {
#line 152 "scene_edge_hit.lusl"
        return WaveQuery::Unsupported;
    }
#line 153 "scene_edge_hit.lusl"
    outErrorWorld = coordinateErrorWorld;
    return WaveQuery::Ready;
}
#line 158 "scene_edge_hit.lusl"
struct EdgeHitNeighborhood
{
    float3 CenterWorld;
    float RadiusWorld;
};
#line 164 "scene_edge_hit.lusl"
bool IsBoxNearEdgeHit(EdgeHitNeighborhood neighborhood, float3 minimumWorld, float3 maximumWorld)
{
    float3 gapWorld = max(minimumWorld - neighborhood.CenterWorld, neighborhood.CenterWorld - maximumWorld);
    return (neighborhood.RadiusWorld >= 0.0f) && (all(gapWorld <= float3(neighborhood.RadiusWorld)) == true);
}
#line 171 "scene_edge_hit.lusl"
bool IsTriangleNearEdgeHit(EdgeHitNeighborhood neighborhood, TriangleData candidate)
{
    float3 position0World = GetUtdCorner(candidate, 0u);
    float3 position1World = GetUtdCorner(candidate, 1u);
    float3 position2World = GetUtdCorner(candidate, 2u);
    if (IsBoxNearEdgeHit(neighborhood, min(position0World, min(position1World, position2World)), max(position0World, max(position1World, position2World))) == false)
    {
#line 179 "scene_edge_hit.lusl"
        return false;
    }
#line 180 "scene_edge_hit.lusl"
    float extentWorld = max(length(position0World - neighborhood.CenterWorld), max(length(position1World - neighborhood.CenterWorld), length(position2World - neighborhood.CenterWorld)));
#line 183 "scene_edge_hit.lusl"
    float distanceWorld = length(ComputeTriangleOffset(neighborhood.CenterWorld, position0World, position1World, position2World));
#line 185 "scene_edge_hit.lusl"
    return distanceWorld <= (neighborhood.RadiusWorld + (extentWorld * SCENE_EDGE_HIT_ERROR_FACTOR));
}
#line 191 "scene_edge_hit.lusl"
WaveQuery FindEdgeHitFaces(SceneContext scene, float3 beginWorld, float3 endWorld, uint instance, EdgeHitNeighborhood neighborhood, uint stackCapacity, inout EdgeHitSearchCost inoutCost, out uint2 outFaces, out uint outFaceCount, out bool outHasNeighbor)
{
#line 202 "scene_edge_hit.lusl"
    outFaces = uint2(SCENE_INVALID_INDEX);
    outFaceCount = 0u;
    outHasNeighbor = false;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    if (nodeCount == 0u)
    {
#line 207 "scene_edge_hit.lusl"
        return WaveQuery::Unsupported;
    }
#line 208 "scene_edge_hit.lusl"
    uint stack[64];
    uint stackCount = 1u;
    stack[0u] = 0u;
    inoutCost.StackPeak = 1u;
    while (stackCount > 0u)
    {
        stackCount--;
        uint nodeIndex = stack[stackCount];
#line 217 "scene_edge_hit.lusl"
        if (inoutCost.NodeVisits >= nodeCount)
        {
#line 218 "scene_edge_hit.lusl"
            return WaveQuery::Invalid;
        }
#line 219 "scene_edge_hit.lusl"
        inoutCost.NodeVisits++;
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if (node.IsValid == false)
        {
#line 222 "scene_edge_hit.lusl"
            return WaveQuery::Invalid;
        }
#line 223 "scene_edge_hit.lusl"
        if ((IsUtdEdgeInsideBounds(node.MinimumWorld, node.MaximumWorld, beginWorld, endWorld) == false) && (IsBoxNearEdgeHit(neighborhood, node.MinimumWorld, node.MaximumWorld) == false))
        {
            continue;
        }
#line 226 "scene_edge_hit.lusl"
        if (node.TriangleCount == 0u)
        {
            if ((stackCount + 2u) > stackCapacity)
            {
#line 229 "scene_edge_hit.lusl"
                return WaveQuery::Capacity;
            }
#line 230 "scene_edge_hit.lusl"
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
#line 242 "scene_edge_hit.lusl"
                return WaveQuery::Invalid;
            }
            if (((FindUtdCorner(candidate, beginWorld) == WAVE_UTD_NO_CORNER) || (FindUtdCorner(candidate, endWorld) == WAVE_UTD_NO_CORNER)) || (GetSceneEdgeHitInstance(triangleIndex) != instance))
            {
#line 248 "scene_edge_hit.lusl"
                if ((outHasNeighbor == false) && (IsTriangleNearEdgeHit(neighborhood, candidate) == true))
                {
#line 249 "scene_edge_hit.lusl"
                    outHasNeighbor = true;
                }
#line 250 "scene_edge_hit.lusl"
                continue;
            }
            if (outFaceCount == SCENE_EDGE_HIT_EDGE_FACES)
            {
#line 253 "scene_edge_hit.lusl"
                return WaveQuery::Unsupported;
            }
#line 254 "scene_edge_hit.lusl"
            outFaces[outFaceCount] = triangleIndex;
            outFaceCount++;
        }
    }
    return WaveQuery::Ready;
}
#line 262 "scene_edge_hit.lusl"
WaveQuery ResolveEdgeHit(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, float lineErrorWorld, uint stackCapacity, out EdgeHit outEdgeHit, out EdgeHitSearchCost outCost, out bool outHasNeighbor)
{
#line 273 "scene_edge_hit.lusl"
    outEdgeHit = LudusSceneEdgeHitZero0();
    outEdgeHit.TriangleIndices = uint2(SCENE_INVALID_INDEX);
    outCost = LudusSceneEdgeHitZero1();
    outHasNeighbor = false;
    if (((scene.Version != SCENE_INTERFACE_VERSION) || (stackCapacity == 0u)) || (stackCapacity > 64u))
    {
#line 278 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 279 "scene_edge_hit.lusl"
    if (IsSceneViewTriangleOnly(scene) == false)
    {
#line 280 "scene_edge_hit.lusl"
        return WaveQuery::Unsupported;
    }
#line 281 "scene_edge_hit.lusl"
    if ((((triangleIndex >= Counts.x) || (beginCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (endCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (beginCorner == endCorner))
    {
        return WaveQuery::Invalid;
    }
#line 284 "scene_edge_hit.lusl"
    TriangleData seed = GetTriangle(scene, triangleIndex);
    if (seed.IsValid == false)
    {
#line 286 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 287 "scene_edge_hit.lusl"
    float3 beginWorld = GetUtdCorner(seed, beginCorner);
    float3 endWorld = GetUtdCorner(seed, endCorner);
    float3 seedOppositeWorld = GetUtdCorner(seed, (WAVE_UTD_CORNER_INDEX_SUM - beginCorner) - endCorner);
    UtdEdge edge;
    if (((((IsFiniteBits(beginWorld) == false) || (IsFiniteBits(endWorld) == false)) || (IsFiniteBits(seedOppositeWorld) == false)) || (IsFiniteBits(pointWorld) == false)) || (TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, seedOppositeWorld, 1u, edge) == false))
    {
#line 294 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 295 "scene_edge_hit.lusl"
    float3 errorWorld;
    WaveQuery placement = CheckEdgeHitPlacement(beginWorld, endWorld, pointWorld, errorWorld);
    if (placement != WaveQuery::Ready)
    {
#line 298 "scene_edge_hit.lusl"
        return placement;
    }
#line 299 "scene_edge_hit.lusl"
    uint instance = GetSceneEdgeHitInstance(triangleIndex);
    EdgeHitNeighborhood neighborhood;
    neighborhood.CenterWorld = pointWorld;
    neighborhood.RadiusWorld = (lineErrorWorld < 0.0f) ? (-1.0f) : (length(errorWorld) + lineErrorWorld);
    uint2 faces;
    uint faceCount;
    WaveQuery search = FindEdgeHitFaces(scene, beginWorld, endWorld, instance, neighborhood, stackCapacity, outCost, faces, faceCount, outHasNeighbor);
#line 315 "scene_edge_hit.lusl"
    if (search != WaveQuery::Ready)
    {
#line 316 "scene_edge_hit.lusl"
        return search;
    }
    if ((faces.x != triangleIndex) && (faces.y != triangleIndex))
    {
#line 319 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 320 "scene_edge_hit.lusl"
    for (uint face = 0u; face < faceCount; face++)
    {
        if (IsSceneEdgeHitFaceMasked(faces[face]) == true)
        {
#line 323 "scene_edge_hit.lusl"
            return WaveQuery::Unsupported;
        }
    }
#line 325 "scene_edge_hit.lusl"
    if (faceCount == SCENE_EDGE_HIT_EDGE_FACES)
    {
        TriangleData other = GetTriangle(scene, (faces.x == triangleIndex) ? faces.y : faces.x);
        uint otherBegin = FindUtdCorner(other, beginWorld);
        uint otherEnd = FindUtdCorner(other, endWorld);
        float3 otherOppositeWorld = GetUtdCorner(other, (WAVE_UTD_CORNER_INDEX_SUM - otherBegin) - otherEnd);
        if ((IsFiniteBits(otherOppositeWorld) == false) || (TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, otherOppositeWorld, faceCount, edge) == false))
        {
            return WaveQuery::Invalid;
        }
        float cosine = dot(edge.FaceDirectionsWorld[0u], edge.FaceDirectionsWorld[1u]);
        if (((all(asuint(otherOppositeWorld) == asuint(seedOppositeWorld)) == true) || (cosine > (1.0f - 0.000001f))) || (cosine < (0.000001f - 1.0f)))
        {
            return WaveQuery::Unsupported;
        }
    }
#line 340 "scene_edge_hit.lusl"
    outEdgeHit.PositionWorld = pointWorld;
    outEdgeHit.PositionErrorWorld = errorWorld;
    outEdgeHit.Generation = scene.Generation;
    outEdgeHit.InstanceIndex = instance;
    outEdgeHit.SeedTriangleIndex = triangleIndex;
    outEdgeHit.BeginCorner = beginCorner;
    outEdgeHit.EndCorner = endCorner;
    outEdgeHit.TriangleIndices = (faceCount == 1u) ? uint2(faces.x, SCENE_INVALID_INDEX) : uint2(min(faces.x, faces.y), max(faces.x, faces.y));
#line 349 "scene_edge_hit.lusl"
    outEdgeHit.FaceCount = faceCount;
    outEdgeHit.IsValid = true;
    return WaveQuery::Ready;
}
#line 355 "scene_edge_hit.lusl"
WaveQuery MakeEdgeHitWithCost(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, uint stackCapacity, out EdgeHit outEdgeHit, out EdgeHitSearchCost outCost)
{
#line 364 "scene_edge_hit.lusl"
    bool hasUnusedNeighbor;
    return ResolveEdgeHit(scene, triangleIndex, beginCorner, endCorner, pointWorld, (-1.0f), stackCapacity, outEdgeHit, outCost, hasUnusedNeighbor);
}
#line 387 "scene_edge_hit.lusl"
WaveQuery MakeEdgeHit(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, out EdgeHit outEdgeHit)
{
#line 394 "scene_edge_hit.lusl"
    EdgeHitSearchCost unusedCost;
    return MakeEdgeHitWithCost(scene, triangleIndex, beginCorner, endCorner, pointWorld, 64u, outEdgeHit, unusedCost);
}
#line 407 "scene_edge_hit.lusl"
bool IsEdgeHitCurrent(SceneContext scene, EdgeHit edgeHit)
{
    if (((((((((scene.Version != SCENE_INTERFACE_VERSION) || (edgeHit.IsValid == false)) || (all(edgeHit.Generation == scene.Generation) == false)) || (edgeHit.FaceCount == 0u)) || (edgeHit.FaceCount > SCENE_EDGE_HIT_EDGE_FACES)) || (edgeHit.SeedTriangleIndex >= Counts.x)) || (edgeHit.BeginCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (edgeHit.EndCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (edgeHit.BeginCorner == edgeHit.EndCorner))
    {
#line 414 "scene_edge_hit.lusl"
        return false;
    }
#line 415 "scene_edge_hit.lusl"
    bool isKnifeEdge = edgeHit.FaceCount == 1u;
    uint2 faces = edgeHit.TriangleIndices;
    if ((((faces.x >= Counts.x) || ((isKnifeEdge == true) && (faces.y != SCENE_INVALID_INDEX))) || ((isKnifeEdge == false) && ((faces.y >= Counts.x) || (faces.x >= faces.y)))) || ((faces.x != edgeHit.SeedTriangleIndex) && (faces.y != edgeHit.SeedTriangleIndex)))
    {
#line 420 "scene_edge_hit.lusl"
        return false;
    }
#line 421 "scene_edge_hit.lusl"
    TriangleData seed = GetTriangle(scene, edgeHit.SeedTriangleIndex);
    float3 beginWorld = GetUtdCorner(seed, edgeHit.BeginCorner);
    float3 endWorld = GetUtdCorner(seed, edgeHit.EndCorner);
    for (uint face = 0u; face < edgeHit.FaceCount; face++)
    {
        TriangleData triangle = GetTriangle(scene, faces[face]);
        if (((GetSceneEdgeHitInstance(faces[face]) != edgeHit.InstanceIndex) || (FindUtdCorner(triangle, beginWorld) == WAVE_UTD_NO_CORNER)) || (FindUtdCorner(triangle, endWorld) == WAVE_UTD_NO_CORNER))
        {
#line 430 "scene_edge_hit.lusl"
            return false;
        }
    }
#line 432 "scene_edge_hit.lusl"
    return true;
}
// clang-format on
