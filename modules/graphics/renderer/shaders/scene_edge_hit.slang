// Generated from scene_edge_hit.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Checked diffraction points on mesh edges (issue 3941). scene_shader.slang includes this file after
// wave_connection.slang and shares the UTD corner matching (FindUtdCorner, GetUtdCorner), the edge's hierarchy
// containment test (IsUtdEdgeInsideBounds) and its stack bound with FindWaveEdgeFacesOutsideRegion. The CPU twin is
// scene_edge_hit.h. docs/architecture/shared-scene-shader-contract.md, "Construct a checked edge", owns the contract.
// The graph instance that the packed triangle records, as SurfaceHit.InstanceIndex reports it.
// Whether the triangle's material is alpha masked, so that its coverage varies along the edge.
// Every triangle of `instance` with corners at beginWorld and endWorld, bit for bit in either order, through the
// geometry hierarchy (FindEdgeHitFaces in the CPU twin). Ready publishes one or two faces in traversal order;
// Unsupported means a third, Capacity a full stack and Invalid a malformed hierarchy or triangle.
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
#line 84 "scene_edge_hit.lusl"
static const float SCENE_EDGE_HIT_ERROR_FACTOR = (16.0f * 5.9604644775390625e-8f) / (1.0f - (16.0f * 5.9604644775390625e-8f));
#line 91 "scene_edge_hit.lusl"
struct EdgeHit
{
#line 94 "scene_edge_hit.lusl"
    float3 PositionWorld;
#line 97 "scene_edge_hit.lusl"
    float3 PositionErrorWorld;
#line 99 "scene_edge_hit.lusl"
    uint2 Generation;
#line 101 "scene_edge_hit.lusl"
    uint InstanceIndex;
#line 103 "scene_edge_hit.lusl"
    uint SeedTriangleIndex;
    uint BeginCorner;
    uint EndCorner;
#line 107 "scene_edge_hit.lusl"
    uint2 TriangleIndices;
#line 109 "scene_edge_hit.lusl"
    uint FaceCount;
    bool IsValid;
};
#line 113 "scene_edge_hit.lusl"
struct EdgeHitSearchCost
{
#line 116 "scene_edge_hit.lusl"
    uint NodeVisits;
#line 118 "scene_edge_hit.lusl"
    uint StackPeak;
};
#line 122 "scene_edge_hit.lusl"
uint GetSceneEdgeHitInstance(uint triangleIndex)
{
    return asuint(SceneValue((triangleIndex * 16u) + 3u).w);
}
#line 127 "scene_edge_hit.lusl"
bool IsSceneEdgeHitFaceMasked(uint triangleIndex)
{
    return asuint(Surface(triangleIndex, 5u).z) != 0u;
}
#line 134 "scene_edge_hit.lusl"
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
#line 147 "scene_edge_hit.lusl"
    if (((length(residualWorld) > uncertaintyWorld) || ((alongWorld + uncertaintyWorld) < 0.0f)) || ((alongWorld - uncertaintyWorld) > lengthWorld))
    {
        return WaveQuery::Invalid;
    }
#line 150 "scene_edge_hit.lusl"
    if (((alongWorld - uncertaintyWorld) <= 0.0f) || ((alongWorld + uncertaintyWorld) >= lengthWorld))
    {
#line 151 "scene_edge_hit.lusl"
        return WaveQuery::Unsupported;
    }
#line 152 "scene_edge_hit.lusl"
    outErrorWorld = coordinateErrorWorld;
    return WaveQuery::Ready;
}
#line 158 "scene_edge_hit.lusl"
WaveQuery FindEdgeHitFaces(SceneContext scene, float3 beginWorld, float3 endWorld, uint instance, uint stackCapacity, inout EdgeHitSearchCost inoutCost, out uint2 outFaces, out uint outFaceCount)
{
#line 167 "scene_edge_hit.lusl"
    outFaces = uint2(SCENE_INVALID_INDEX);
    outFaceCount = 0u;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    if (nodeCount == 0u)
    {
#line 171 "scene_edge_hit.lusl"
        return WaveQuery::Unsupported;
    }
#line 172 "scene_edge_hit.lusl"
    uint stack[64];
    uint stackCount = 1u;
    stack[0u] = 0u;
    inoutCost.StackPeak = 1u;
    while (stackCount > 0u)
    {
        stackCount--;
        uint nodeIndex = stack[stackCount];
#line 181 "scene_edge_hit.lusl"
        if (inoutCost.NodeVisits >= nodeCount)
        {
#line 182 "scene_edge_hit.lusl"
            return WaveQuery::Invalid;
        }
#line 183 "scene_edge_hit.lusl"
        inoutCost.NodeVisits++;
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if (node.IsValid == false)
        {
#line 186 "scene_edge_hit.lusl"
            return WaveQuery::Invalid;
        }
#line 187 "scene_edge_hit.lusl"
        if (IsUtdEdgeInsideBounds(node.MinimumWorld, node.MaximumWorld, beginWorld, endWorld) == false)
        {
#line 188 "scene_edge_hit.lusl"
            continue;
        }
#line 189 "scene_edge_hit.lusl"
        if (node.TriangleCount == 0u)
        {
            if ((stackCount + 2u) > stackCapacity)
            {
#line 192 "scene_edge_hit.lusl"
                return WaveQuery::Capacity;
            }
#line 193 "scene_edge_hit.lusl"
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
#line 205 "scene_edge_hit.lusl"
                return WaveQuery::Invalid;
            }
#line 206 "scene_edge_hit.lusl"
            if ((FindUtdCorner(candidate, beginWorld) == WAVE_UTD_NO_CORNER) || (FindUtdCorner(candidate, endWorld) == WAVE_UTD_NO_CORNER))
            {
                continue;
            }
            if (GetSceneEdgeHitInstance(triangleIndex) != instance)
            {
#line 211 "scene_edge_hit.lusl"
                continue;
            }
#line 212 "scene_edge_hit.lusl"
            if (outFaceCount == SCENE_EDGE_HIT_EDGE_FACES)
            {
#line 213 "scene_edge_hit.lusl"
                return WaveQuery::Unsupported;
            }
#line 214 "scene_edge_hit.lusl"
            outFaces[outFaceCount] = triangleIndex;
            outFaceCount++;
        }
    }
    return WaveQuery::Ready;
}
#line 222 "scene_edge_hit.lusl"
WaveQuery MakeEdgeHitWithCost(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, uint stackCapacity, out EdgeHit outEdgeHit, out EdgeHitSearchCost outCost)
{
#line 231 "scene_edge_hit.lusl"
    outEdgeHit = LudusSceneEdgeHitZero0();
    outEdgeHit.TriangleIndices = uint2(SCENE_INVALID_INDEX);
    outCost = LudusSceneEdgeHitZero1();
    if (((scene.Version != SCENE_INTERFACE_VERSION) || (stackCapacity == 0u)) || (stackCapacity > 64u))
    {
#line 235 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 236 "scene_edge_hit.lusl"
    if (IsSceneViewTriangleOnly(scene) == false)
    {
#line 237 "scene_edge_hit.lusl"
        return WaveQuery::Unsupported;
    }
#line 238 "scene_edge_hit.lusl"
    if ((((triangleIndex >= Counts.x) || (beginCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (endCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (beginCorner == endCorner))
    {
        return WaveQuery::Invalid;
    }
#line 241 "scene_edge_hit.lusl"
    TriangleData seed = GetTriangle(scene, triangleIndex);
    if (seed.IsValid == false)
    {
#line 243 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 244 "scene_edge_hit.lusl"
    float3 beginWorld = GetUtdCorner(seed, beginCorner);
    float3 endWorld = GetUtdCorner(seed, endCorner);
    float3 seedOppositeWorld = GetUtdCorner(seed, (WAVE_UTD_CORNER_INDEX_SUM - beginCorner) - endCorner);
    UtdEdge edge;
    if (((((IsFiniteBits(beginWorld) == false) || (IsFiniteBits(endWorld) == false)) || (IsFiniteBits(seedOppositeWorld) == false)) || (IsFiniteBits(pointWorld) == false)) || (TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, seedOppositeWorld, 1u, edge) == false))
    {
#line 251 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 252 "scene_edge_hit.lusl"
    float3 errorWorld;
    WaveQuery placement = CheckEdgeHitPlacement(beginWorld, endWorld, pointWorld, errorWorld);
    if (placement != WaveQuery::Ready)
    {
#line 255 "scene_edge_hit.lusl"
        return placement;
    }
#line 256 "scene_edge_hit.lusl"
    uint instance = GetSceneEdgeHitInstance(triangleIndex);
    uint2 faces;
    uint faceCount;
    WaveQuery search = FindEdgeHitFaces(scene, beginWorld, endWorld, instance, stackCapacity, outCost, faces, faceCount);
#line 261 "scene_edge_hit.lusl"
    if (search != WaveQuery::Ready)
    {
#line 262 "scene_edge_hit.lusl"
        return search;
    }
    if ((faces.x != triangleIndex) && (faces.y != triangleIndex))
    {
#line 265 "scene_edge_hit.lusl"
        return WaveQuery::Invalid;
    }
#line 266 "scene_edge_hit.lusl"
    for (uint face = 0u; face < faceCount; face++)
    {
        if (IsSceneEdgeHitFaceMasked(faces[face]) == true)
        {
#line 269 "scene_edge_hit.lusl"
            return WaveQuery::Unsupported;
        }
    }
#line 271 "scene_edge_hit.lusl"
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
#line 286 "scene_edge_hit.lusl"
    outEdgeHit.PositionWorld = pointWorld;
    outEdgeHit.PositionErrorWorld = errorWorld;
    outEdgeHit.Generation = scene.Generation;
    outEdgeHit.InstanceIndex = instance;
    outEdgeHit.SeedTriangleIndex = triangleIndex;
    outEdgeHit.BeginCorner = beginCorner;
    outEdgeHit.EndCorner = endCorner;
    outEdgeHit.TriangleIndices = (faceCount == 1u) ? uint2(faces.x, SCENE_INVALID_INDEX) : uint2(min(faces.x, faces.y), max(faces.x, faces.y));
#line 295 "scene_edge_hit.lusl"
    outEdgeHit.FaceCount = faceCount;
    outEdgeHit.IsValid = true;
    return WaveQuery::Ready;
}
#line 310 "scene_edge_hit.lusl"
WaveQuery MakeEdgeHit(SceneContext scene, uint triangleIndex, uint beginCorner, uint endCorner, float3 pointWorld, out EdgeHit outEdgeHit)
{
#line 317 "scene_edge_hit.lusl"
    EdgeHitSearchCost unusedCost;
    return MakeEdgeHitWithCost(scene, triangleIndex, beginCorner, endCorner, pointWorld, 64u, outEdgeHit, unusedCost);
}
#line 330 "scene_edge_hit.lusl"
bool IsEdgeHitCurrent(SceneContext scene, EdgeHit edgeHit)
{
    if (((((((((scene.Version != SCENE_INTERFACE_VERSION) || (edgeHit.IsValid == false)) || (all(edgeHit.Generation == scene.Generation) == false)) || (edgeHit.FaceCount == 0u)) || (edgeHit.FaceCount > SCENE_EDGE_HIT_EDGE_FACES)) || (edgeHit.SeedTriangleIndex >= Counts.x)) || (edgeHit.BeginCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (edgeHit.EndCorner >= WAVE_UTD_TRIANGLE_CORNERS)) || (edgeHit.BeginCorner == edgeHit.EndCorner))
    {
#line 337 "scene_edge_hit.lusl"
        return false;
    }
#line 338 "scene_edge_hit.lusl"
    bool isKnifeEdge = edgeHit.FaceCount == 1u;
    uint2 faces = edgeHit.TriangleIndices;
    if ((((faces.x >= Counts.x) || ((isKnifeEdge == true) && (faces.y != SCENE_INVALID_INDEX))) || ((isKnifeEdge == false) && ((faces.y >= Counts.x) || (faces.x >= faces.y)))) || ((faces.x != edgeHit.SeedTriangleIndex) && (faces.y != edgeHit.SeedTriangleIndex)))
    {
#line 343 "scene_edge_hit.lusl"
        return false;
    }
#line 344 "scene_edge_hit.lusl"
    TriangleData seed = GetTriangle(scene, edgeHit.SeedTriangleIndex);
    float3 beginWorld = GetUtdCorner(seed, edgeHit.BeginCorner);
    float3 endWorld = GetUtdCorner(seed, edgeHit.EndCorner);
    for (uint face = 0u; face < edgeHit.FaceCount; face++)
    {
        TriangleData triangle = GetTriangle(scene, faces[face]);
        if (((GetSceneEdgeHitInstance(faces[face]) != edgeHit.InstanceIndex) || (FindUtdCorner(triangle, beginWorld) == WAVE_UTD_NO_CORNER)) || (FindUtdCorner(triangle, endWorld) == WAVE_UTD_NO_CORNER))
        {
#line 353 "scene_edge_hit.lusl"
            return false;
        }
    }
#line 355 "scene_edge_hit.lusl"
    return true;
}
// clang-format on
