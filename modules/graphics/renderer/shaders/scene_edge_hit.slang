#pragma once
// Checked diffraction points on mesh edges (issue 3941). scene_shader.slang includes this file after
// wave_connection.slang and shares the UTD corner matching (FindUtdCorner, GetUtdCorner), the edge's hierarchy
// containment test (IsUtdEdgeInsideBounds) and its stack bound with FindWaveEdgeFacesOutsideRegion. The CPU twin is
// scene_edge_hit.h. docs/architecture/shared-scene-shader-contract.md, "Construct a checked edge", owns the contract.

/// MakeEdgeHit's per-component error factor gamma(n) = n u / (1 - n u) for n roundings of unit roundoff u.
static const float SCENE_EDGE_HIT_ERROR_FACTOR =
    LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS * LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF /
    (1 - LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS * LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF);

/// A point strictly inside one mesh edge, with the identities of the opaque triangles that meet along it. Build one
/// with MakeEdgeHit from a UTD diffraction point. It is invocation-local and belongs to one scene generation: check
/// IsEdgeHitCurrent before using one that another pass stored.
struct EdgeHit
{
    /// The point MakeEdgeHit received, in world metres, unchanged: never projected onto the edge or clamped.
    float3 PositionWorld;
    /// Per-component bound in metres on the distance from PositionWorld to the exact edge point it stands for: the
    /// binary32 rounding of the point's reconstruction and of the check, relative to the stored world corners.
    float3 PositionErrorWorld;
    /// SceneContext.Generation of the scene that resolved the faces.
    uint2 Generation;
    /// Graph instance (SurfaceHit.InstanceIndex) that owns every face.
    uint InstanceIndex;
    /// The packed GetTriangle index and its two local corners, in [0, 2], that MakeEdgeHit received.
    uint SeedTriangleIndex;
    uint BeginCorner;
    uint EndCorner;
    /// Packed GetTriangle indices of the faces in ascending order. .y is SCENE_INVALID_INDEX for a knife edge.
    uint2 TriangleIndices;
    /// 1 for a knife edge (one face), 2 for a wedge (UTD_EDGE_FACE_CAPACITY).
    uint FaceCount;
    bool IsValid;
};
/// Geometry hierarchy cost of one MakeEdgeHitWithCost call, measured separately for time and memory.
struct EdgeHitSearchCost
{
    /// Hierarchy nodes read. Never more than GetGeometryHierarchyNodeCount.
    uint NodeVisits;
    /// Most nodes waiting on the traversal stack at once. Never more than the stack capacity.
    uint StackPeak;
};

// The graph instance that the packed triangle records, as SurfaceHit.InstanceIndex reports it.
static uint GetSceneEdgeHitInstance(uint triangleIndex)
{
    return asuint(SceneValue(triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + LUDUS_GRAPH_INSTANCE_WORD).w);
}
// Whether the triangle's material is alpha masked, so that its coverage varies along the edge.
static bool IsSceneEdgeHitFaceMasked(uint triangleIndex)
{
    return asuint(Surface(triangleIndex, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).z) != 0;
}
/// Check that pointWorld lies on the line through beginWorld and endWorld within its rounding error, and strictly
/// inside the segment clear of both ends (CheckEdgeHitPlacement in the CPU twin). Ready publishes the error bound;
/// Invalid means off the line or past an end, Unsupported an interval that touches a vertex (corner diffraction).
WaveQuery CheckEdgeHitPlacement(float3 beginWorld, float3 endWorld, float3 pointWorld, out float3 outErrorWorld)
{
    outErrorWorld = float3(0);
    float3 edgeWorld = endWorld - beginWorld;
    float3 offsetWorld = pointWorld - beginWorld;
    float lengthWorld = sqrt(dot(edgeWorld, edgeWorld));
    float alongWorld = dot(offsetWorld, edgeWorld) / lengthWorld;
    float3 residualWorld = offsetWorld - edgeWorld * (alongWorld / lengthWorld);
    float3 errorWorld = (abs(beginWorld) + abs(endWorld) + abs(pointWorld)) * SCENE_EDGE_HIT_ERROR_FACTOR;
    float uncertaintyWorld = length(errorWorld);
    if (IsFiniteBits(lengthWorld) == false || IsFiniteBits(alongWorld) == false ||
        IsFiniteBits(residualWorld) == false || IsFiniteBits(uncertaintyWorld) == false)
        return WaveQuery::Invalid;
    if (length(residualWorld) > uncertaintyWorld || alongWorld + uncertaintyWorld < 0 ||
        alongWorld - uncertaintyWorld > lengthWorld)
        return WaveQuery::Invalid;
    if (alongWorld - uncertaintyWorld <= 0 || alongWorld + uncertaintyWorld >= lengthWorld)
        return WaveQuery::Unsupported;
    outErrorWorld = errorWorld;
    return WaveQuery::Ready;
}
/// A ball around an edge point in which FindEdgeHitFaces looks for triangles other than the edge's faces. A negative
/// radius disables the search, which then visits the same hierarchy nodes as without a ball.
struct EdgeHitNeighborhood
{
    float3 CenterWorld;
    float RadiusWorld;
};
// Whether a hierarchy node's box or a triangle's bounds come within the neighborhood's radius of its center.
static bool IsBoxNearEdgeHit(EdgeHitNeighborhood neighborhood, float3 minimumWorld, float3 maximumWorld)
{
    float3 gapWorld = max(minimumWorld - neighborhood.CenterWorld, neighborhood.CenterWorld - maximumWorld);
    return neighborhood.RadiusWorld >= 0 && all(gapWorld <= neighborhood.RadiusWorld) == true;
}
// Whether a triangle may come within the neighborhood's radius of its center. The distance's own rounding error grows
// with the triangle's extent and widens the radius, so a triangle that reaches the ball is never missed.
static bool IsTriangleNearEdgeHit(EdgeHitNeighborhood neighborhood, TriangleData candidate)
{
    float3 position0World = GetUtdCorner(candidate, 0);
    float3 position1World = GetUtdCorner(candidate, 1);
    float3 position2World = GetUtdCorner(candidate, 2);
    if (IsBoxNearEdgeHit(neighborhood,
                         min(position0World, min(position1World, position2World)),
                         max(position0World, max(position1World, position2World))) == false)
        return false;
    float extentWorld =
        max(length(position0World - neighborhood.CenterWorld),
            max(length(position1World - neighborhood.CenterWorld), length(position2World - neighborhood.CenterWorld)));
    float distanceWorld =
        length(ComputeTriangleOffset(neighborhood.CenterWorld, position0World, position1World, position2World));
    return distanceWorld <= neighborhood.RadiusWorld + extentWorld * SCENE_EDGE_HIT_ERROR_FACTOR;
}
// Every triangle of `instance` with corners at beginWorld and endWorld, bit for bit in either order, through the
// geometry hierarchy (FindEdgeHitFaces in the CPU twin). Ready publishes one or two faces in traversal order and
// whether any other triangle, of any instance and alpha mode, comes within `neighborhood`; Unsupported means a third
// face, Capacity a full stack and Invalid a malformed hierarchy or triangle.
static WaveQuery FindEdgeHitFaces(SceneContext scene,
                                  float3 beginWorld,
                                  float3 endWorld,
                                  uint instance,
                                  EdgeHitNeighborhood neighborhood,
                                  uint stackCapacity,
                                  inout EdgeHitSearchCost inoutCost,
                                  out uint2 outFaces,
                                  out uint outFaceCount,
                                  out bool outHasNeighbor)
{
    outFaces = uint2(SCENE_INVALID_INDEX);
    outFaceCount = 0;
    outHasNeighbor = false;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    if (nodeCount == 0)
        return WaveQuery::Unsupported;
    uint stack[LUDUS_REFERENCE_STACK_SIZE];
    uint stackCount = 1;
    stack[0] = 0;
    inoutCost.StackPeak = 1;
    while (stackCount > 0)
    {
        uint nodeIndex = stack[--stackCount];
        // A tree reads each node once; more reads mean a cycle.
        if (inoutCost.NodeVisits >= nodeCount)
            return WaveQuery::Invalid;
        ++inoutCost.NodeVisits;
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if (node.IsValid == false)
            return WaveQuery::Invalid;
        if (IsUtdEdgeInsideBounds(node.MinimumWorld, node.MaximumWorld, beginWorld, endWorld) == false &&
            IsBoxNearEdgeHit(neighborhood, node.MinimumWorld, node.MaximumWorld) == false)
            continue;
        if (node.TriangleCount == 0)
        {
            if (stackCount + 2 > stackCapacity)
                return WaveQuery::Capacity;
            stack[stackCount++] = node.Right;
            stack[stackCount++] = node.Left;
            inoutCost.StackPeak = max(inoutCost.StackPeak, stackCount);
            continue;
        }
        for (uint slot = 0; slot < node.TriangleCount; ++slot)
        {
            uint triangleIndex = GetGeometryHierarchyTriangle(scene, node.FirstTriangle + slot);
            TriangleData candidate = GetTriangle(scene, triangleIndex);
            if (candidate.IsValid == false)
                return WaveQuery::Invalid;
            // Coincident faces of other instances remain occluders, not faces of this edge.
            if (FindUtdCorner(candidate, beginWorld) == WAVE_UTD_NO_CORNER ||
                FindUtdCorner(candidate, endWorld) == WAVE_UTD_NO_CORNER ||
                GetSceneEdgeHitInstance(triangleIndex) != instance)
            {
                if (outHasNeighbor == false && IsTriangleNearEdgeHit(neighborhood, candidate) == true)
                    outHasNeighbor = true;
                continue;
            }
            if (outFaceCount == WAVE_UTD_MAX_EDGE_FACES)
                return WaveQuery::Unsupported;
            outFaces[outFaceCount++] = triangleIndex;
        }
    }
    return WaveQuery::Ready;
}
// MakeEdgeHitWithCost, which also reports whether a triangle other than the faces comes within the point's error bound
// plus lineErrorWorld metres of it. A negative lineErrorWorld skips that search and reports false.
static WaveQuery ResolveEdgeHit(SceneContext scene,
                                uint triangleIndex,
                                uint beginCorner,
                                uint endCorner,
                                float3 pointWorld,
                                float lineErrorWorld,
                                uint stackCapacity,
                                out EdgeHit outEdgeHit,
                                out EdgeHitSearchCost outCost,
                                out bool outHasNeighbor)
{
    outEdgeHit = (EdgeHit)0;
    outEdgeHit.TriangleIndices = uint2(SCENE_INVALID_INDEX);
    outCost = (EdgeHitSearchCost)0;
    outHasNeighbor = false;
    if (scene.Version != SCENE_INTERFACE_VERSION || stackCapacity == 0 || stackCapacity > LUDUS_REFERENCE_STACK_SIZE)
        return WaveQuery::Invalid;
    if (IsSceneViewTriangleOnly(scene) == false)
        return WaveQuery::Unsupported;
    if (triangleIndex >= Counts.x || beginCorner >= WAVE_UTD_TRIANGLE_CORNERS ||
        endCorner >= WAVE_UTD_TRIANGLE_CORNERS || beginCorner == endCorner)
        return WaveQuery::Invalid;
    TriangleData seed = GetTriangle(scene, triangleIndex);
    if (seed.IsValid == false)
        return WaveQuery::Invalid;
    float3 beginWorld = GetUtdCorner(seed, beginCorner);
    float3 endWorld = GetUtdCorner(seed, endCorner);
    float3 seedOppositeWorld = GetUtdCorner(seed, WAVE_UTD_CORNER_INDEX_SUM - beginCorner - endCorner);
    UtdEdge edge;
    if (IsFiniteBits(beginWorld) == false || IsFiniteBits(endWorld) == false ||
        IsFiniteBits(seedOppositeWorld) == false || IsFiniteBits(pointWorld) == false ||
        TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, seedOppositeWorld, 1, edge) == false)
        return WaveQuery::Invalid;
    float3 errorWorld;
    WaveQuery placement = CheckEdgeHitPlacement(beginWorld, endWorld, pointWorld, errorWorld);
    if (placement != WaveQuery::Ready)
        return placement;
    uint instance = GetSceneEdgeHitInstance(triangleIndex);
    EdgeHitNeighborhood neighborhood;
    neighborhood.CenterWorld = pointWorld;
    neighborhood.RadiusWorld = lineErrorWorld < 0 ? -1 : length(errorWorld) + lineErrorWorld;
    uint2 faces;
    uint faceCount;
    WaveQuery search = FindEdgeHitFaces(scene,
                                        beginWorld,
                                        endWorld,
                                        instance,
                                        neighborhood,
                                        stackCapacity,
                                        outCost,
                                        faces,
                                        faceCount,
                                        outHasNeighbor);
    if (search != WaveQuery::Ready)
        return search;
    // The hierarchy must reach the seed itself.
    if (faces.x != triangleIndex && faces.y != triangleIndex)
        return WaveQuery::Invalid;
    for (uint face = 0; face < faceCount; ++face)
    {
        if (IsSceneEdgeHitFaceMasked(faces[face]) == true)
            return WaveQuery::Unsupported;
    }
    if (faceCount == WAVE_UTD_MAX_EDGE_FACES)
    {
        TriangleData other = GetTriangle(scene, faces.x == triangleIndex ? faces.y : faces.x);
        uint otherBegin = FindUtdCorner(other, beginWorld);
        uint otherEnd = FindUtdCorner(other, endWorld);
        float3 otherOppositeWorld = GetUtdCorner(other, WAVE_UTD_CORNER_INDEX_SUM - otherBegin - otherEnd);
        if (IsFiniteBits(otherOppositeWorld) == false ||
            TryMakeUtdEdge(beginWorld, endWorld, seedOppositeWorld, otherOppositeWorld, faceCount, edge) == false)
            return WaveQuery::Invalid;
        // A repeated face, a zero-angle fin or a flat edge has no wedge to diffract.
        float cosine = dot(edge.FaceDirectionsWorld[0], edge.FaceDirectionsWorld[1]);
        if (all(asuint(otherOppositeWorld) == asuint(seedOppositeWorld)) == true ||
            cosine > 1 - LUDUS_WAVE_UTD_FLAT_EDGE_COSINE || cosine < LUDUS_WAVE_UTD_FLAT_EDGE_COSINE - 1)
            return WaveQuery::Unsupported;
    }
    outEdgeHit.PositionWorld = pointWorld;
    outEdgeHit.PositionErrorWorld = errorWorld;
    outEdgeHit.Generation = scene.Generation;
    outEdgeHit.InstanceIndex = instance;
    outEdgeHit.SeedTriangleIndex = triangleIndex;
    outEdgeHit.BeginCorner = beginCorner;
    outEdgeHit.EndCorner = endCorner;
    outEdgeHit.TriangleIndices =
        faceCount == 1 ? uint2(faces.x, SCENE_INVALID_INDEX) : uint2(min(faces.x, faces.y), max(faces.x, faces.y));
    outEdgeHit.FaceCount = faceCount;
    outEdgeHit.IsValid = true;
    return WaveQuery::Ready;
}
/// MakeEdgeHit with an explicit traversal stack capacity, in [1, LUDUS_REFERENCE_STACK_SIZE], and the hierarchy cost
/// it spent, which outCost reports on every outcome. Tests use a small capacity to reach Capacity.
WaveQuery MakeEdgeHitWithCost(SceneContext scene,
                              uint triangleIndex,
                              uint beginCorner,
                              uint endCorner,
                              float3 pointWorld,
                              uint stackCapacity,
                              out EdgeHit outEdgeHit,
                              out EdgeHitSearchCost outCost)
{
    bool hasUnusedNeighbor;
    return ResolveEdgeHit(scene,
                          triangleIndex,
                          beginCorner,
                          endCorner,
                          pointWorld,
                          -1,
                          stackCapacity,
                          outEdgeHit,
                          outCost,
                          hasUnusedNeighbor);
}
/// Associate a UTD diffraction point with the triangles of one mesh edge. Pass a packed GetTriangle index, two
/// distinct local corners in [0, 2] and the unshifted PointWorld of a diffracting EvaluateUtdEdgeField result for the
/// UtdEdge that TryMakeUtdEdge built from those corners. Every triangle of the seed's graph instance whose corners
/// equal both ends bit for bit is a face, anywhere in the scene, found by a bounded hierarchy walk; coincident faces
/// of other instances are not. One opaque face is a knife edge and two a wedge. Spends no ray query.
///
/// Ready publishes outEdgeHit. Every other outcome clears it: Invalid for bad input or scene data (a corner or
/// triangle out of range, non-finite or degenerate geometry, or a point off the edge line or past an end), Unsupported
/// outside this profile (a point whose error interval touches a vertex, three or more faces, a duplicate or flat pair,
/// an alpha-masked face, or a query view with other representations) and Capacity for a search that exceeded its
/// traversal stack. Admitting the edge as a silhouette in the source's exterior sector stays with the UTD solver.
WaveQuery MakeEdgeHit(SceneContext scene,
                      uint triangleIndex,
                      uint beginCorner,
                      uint endCorner,
                      float3 pointWorld,
                      out EdgeHit outEdgeHit)
{
    EdgeHitSearchCost unusedCost;
    return MakeEdgeHitWithCost(scene,
                               triangleIndex,
                               beginCorner,
                               endCorner,
                               pointWorld,
                               LUDUS_REFERENCE_STACK_SIZE,
                               outEdgeHit,
                               unusedCost);
}
/// Whether edgeHit belongs to this scene: a Ready MakeEdgeHit result of the same generation whose faces still have
/// its instance and both seed corners. Check it before using an EdgeHit that another pass or a buffer supplied. It
/// reads only the named triangles, so it cannot tell whether a new face has joined the edge.
bool IsEdgeHitCurrent(SceneContext scene, EdgeHit edgeHit)
{
    if (scene.Version != SCENE_INTERFACE_VERSION || edgeHit.IsValid == false ||
        all(edgeHit.Generation == scene.Generation) == false || edgeHit.FaceCount == 0 ||
        edgeHit.FaceCount > WAVE_UTD_MAX_EDGE_FACES || edgeHit.SeedTriangleIndex >= Counts.x ||
        edgeHit.BeginCorner >= WAVE_UTD_TRIANGLE_CORNERS || edgeHit.EndCorner >= WAVE_UTD_TRIANGLE_CORNERS ||
        edgeHit.BeginCorner == edgeHit.EndCorner)
        return false;
    bool isKnifeEdge = edgeHit.FaceCount == 1;
    uint2 faces = edgeHit.TriangleIndices;
    if (faces.x >= Counts.x || (isKnifeEdge == true && faces.y != SCENE_INVALID_INDEX) ||
        (isKnifeEdge == false && (faces.y >= Counts.x || faces.x >= faces.y)) ||
        (faces.x != edgeHit.SeedTriangleIndex && faces.y != edgeHit.SeedTriangleIndex))
        return false;
    TriangleData seed = GetTriangle(scene, edgeHit.SeedTriangleIndex);
    float3 beginWorld = GetUtdCorner(seed, edgeHit.BeginCorner);
    float3 endWorld = GetUtdCorner(seed, edgeHit.EndCorner);
    for (uint face = 0; face < edgeHit.FaceCount; ++face)
    {
        TriangleData triangle = GetTriangle(scene, faces[face]);
        if (GetSceneEdgeHitInstance(faces[face]) != edgeHit.InstanceIndex ||
            FindUtdCorner(triangle, beginWorld) == WAVE_UTD_NO_CORNER ||
            FindUtdCorner(triangle, endWorld) == WAVE_UTD_NO_CORNER)
            return false;
    }
    return true;
}
