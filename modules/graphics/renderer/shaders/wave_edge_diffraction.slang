#pragma once
// GPU UTD connection operator; included by wave_connection.slang. See wave_edge_diffraction.cpp for the declared
// field, attribution (Steinberg and Pharr 2026, Section 5.2.2; Kouyoumjian and Pathak 1974) and limits. Edge
// enumeration, coverage, visibility and coherent accumulation execute here on the GPU, mirroring the CPU oracle.
#include "wave_sampling.slang"
#include "wave_utd_edge.slang"
/// Inputs an edge operator shares across the regions of one connection; mirrors WaveEdgeConnection in C++.
struct WaveEdgeConnection
{
    float3 SourceWorld;
    float3 ReceiverWorld;
    float3 DirectionWorld;
    /// Unit transverse axis of the connection frame; the other is cross(DirectionWorld, AxisXWorld).
    float3 AxisXWorld;
    /// +1 or -1: the carried frame's handedness, whose second polarization axis is FrameHandedness *
    /// cross(DirectionWorld, AxisXWorld). Only the polarization of conducting edges reads it.
    float FrameHandedness;
    float DistanceWorld;
    float WavelengthWorld;
    float SigmaWorldSquared;
    /// Envelope cone radius at SourceWorld and its growth per metre of depth (WaveEdgeConnection in
    /// wave_edge_diffraction.h).
    float EnvelopeRadiusWorld;
    float EnvelopeSlope;
    float EndpointEscapeWorld;
    float RoundoffWorld;
    bool IsBallisticBlocked;
    /// Depths from SourceWorld at which this leg's own geometry begins and ends: zero and DistanceWorld for a
    /// straight connection. Past a relay's interface event the source is virtual, so rays are tested only within.
    float LegBeginWorld;
    float LegEndWorld;
    /// Depth from SourceWorld of the Gaussian mode's waist: zero, or DistanceWorld for a distant source.
    float WaistDepthWorld;
    /// A distant source (WaveEdgeConnection::IsDistantSource in wave_edge_diffraction.h): SourceWorld lies on its
    /// virtual source plane, incident rays run parallel to DirectionWorld, and UTD diffracts a plane wave.
    bool IsDistantSource;
    /// The leg's astigmatism in the frame basis, virtual metres; zero for a stigmatic chain.
    WaveLegAstigmatism Astigmatism;
    /// The envelope's cross-section: minor/major ratio (one for a circle) and unit major axis.
    float EnvelopeMinorToMajor;
    float3 EnvelopeAxisXWorld;
};
/// The anisotropic part of a connection's coherent Jones matrix [[I + Linear, Diagonal + Rotation], [Diagonal -
/// Rotation, I - Linear]] in the first leg's transverse frame, with the isotropic field I that the scalar operator
/// returns (WaveJonesAnisotropy in the CPU oracle). Zero unless conducting edges diffract the connection.
struct WaveJonesAnisotropy
{
    float2 Linear;
    float2 Diagonal;
    float2 Rotation;
};
/// first * second (MultiplyJones in the CPU oracle).
WaveJonesMatrix MultiplyWaveJones(WaveJonesMatrix first, WaveJonesMatrix second)
{
    WaveJonesMatrix result;
    result.Isotropic =
        MultiplyWaveField(first.Isotropic, second.Isotropic) + MultiplyWaveField(first.Linear, second.Linear) +
        MultiplyWaveField(first.Diagonal, second.Diagonal) - MultiplyWaveField(first.Rotation, second.Rotation);
    result.Linear =
        MultiplyWaveField(first.Isotropic, second.Linear) + MultiplyWaveField(first.Linear, second.Isotropic) -
        MultiplyWaveField(first.Diagonal, second.Rotation) + MultiplyWaveField(first.Rotation, second.Diagonal);
    result.Diagonal =
        MultiplyWaveField(first.Isotropic, second.Diagonal) + MultiplyWaveField(first.Diagonal, second.Isotropic) +
        MultiplyWaveField(first.Linear, second.Rotation) - MultiplyWaveField(first.Rotation, second.Linear);
    result.Rotation =
        MultiplyWaveField(first.Isotropic, second.Rotation) + MultiplyWaveField(first.Rotation, second.Isotropic) +
        MultiplyWaveField(first.Linear, second.Diagonal) - MultiplyWaveField(first.Diagonal, second.Linear);
    return result;
}
/// (cos 2 psi, sin 2 psi) of the transverse projection of the unit `tangent` on the connection's carried frame: the
/// soft axis of a paraxial edge (MeasureWaveEdgeOrientation in the CPU oracle); zero for an edge along the axis.
float2 MeasureWaveEdgeOrientation(WaveEdgeConnection connection, float3 tangent)
{
    float3 axisYWorld = cross(connection.DirectionWorld, connection.AxisXWorld) * connection.FrameHandedness;
    float x = dot(tangent, connection.AxisXWorld);
    float y = dot(tangent, axisYWorld);
    float lengthSquared = x * x + y * y;
    if (lengthSquared <= 0 || IsFiniteBits(lengthSquared) == false)
        return float2(0);
    return float2(x * x - y * y, 2 * x * y) / lengthSquared;
}
/// radialWorld in the envelope's whitened coordinates, where its cross-section is a circle of its major radius.
float3 WhitenWaveEnvelopeRadial(WaveEdgeConnection connection, float3 radialWorld)
{
    if (connection.EnvelopeMinorToMajor == 1)
        return radialWorld;
    float3 minorWorld = cross(connection.DirectionWorld, connection.EnvelopeAxisXWorld);
    return float3(dot(radialWorld, connection.EnvelopeAxisXWorld),
                  dot(radialWorld, minorWorld) / connection.EnvelopeMinorToMajor,
                  0);
}
/// Whether the transverse radialWorld lies inside the envelope's cross-section of major radius radiusWorld.
bool IsInsideWaveEdgeEnvelope(WaveEdgeConnection connection, float3 radialWorld, float radiusWorld)
{
    float3 whitenedWorld = WhitenWaveEnvelopeRadial(connection, radialWorld);
    return (dot(whitenedWorld, whitenedWorld) > radiusWorld * radiusWorld) == false;
}
/// An edge's paraxial geometry against the connection's axis (AstigmaticEdgeFoot in wave_edge_diffraction.cpp):
/// (depth, offset) of its closest approach to the axis in projection, its transverse unit direction in the frame basis
/// and in the world. False for an edge along the axis.
bool TryMeasureAstigmaticEdgeFoot(WaveEdgeConnection connection,
                                  float3 beginWorld,
                                  float3 endWorld,
                                  out float2 outFoot,
                                  out float2 outTangent,
                                  out float3 outTangentWorld)
{
    outFoot = float2(0);
    outTangent = float2(0);
    outTangentWorld = float3(0);
    float3 axisYWorld = cross(connection.DirectionWorld, connection.AxisXWorld);
    float3 edgeWorld = endWorld - beginWorld;
    float edgeDepthWorld = dot(edgeWorld, connection.DirectionWorld);
    float3 transverseWorld = edgeWorld - connection.DirectionWorld * edgeDepthWorld;
    float transverseLength = length(transverseWorld);
    if (transverseLength <= 0 || IsFiniteBits(transverseLength) == false)
        return false;
    outTangent =
        float2(dot(transverseWorld, connection.AxisXWorld), dot(transverseWorld, axisYWorld)) / transverseLength;
    float3 offsetWorld = beginWorld - connection.SourceWorld;
    float2 beginPlaneWorld = float2(dot(offsetWorld, connection.AxisXWorld), dot(offsetWorld, axisYWorld));
    float alongWorld = -dot(beginPlaneWorld, outTangent);
    outFoot = float2(dot(offsetWorld, connection.DirectionWorld) + edgeDepthWorld * alongWorld / transverseLength,
                     beginPlaneWorld.y * outTangent.x - beginPlaneWorld.x * outTangent.y);
    outTangentWorld = transverseWorld / transverseLength;
    return true;
}
bool IsWaveSymmetricPositive(float3 value)
{
    return value.x > 0 && ComputeWaveSymmetricDeterminant(value) > 0;
}
/// (distance across the edge, stationary shift along it) for one end's apparent-depth matrix (FitAstigmaticSide).
float2 FitAstigmaticWaveSide(float3 depth, float2 foot, float2 tangent)
{
    float2 normal = float2(-tangent.y, tangent.x);
    float3 inverse = InvertWaveSymmetric(depth);
    return float2(EvaluateWaveBilinear(depth, normal, normal),
                  -foot.y * EvaluateWaveBilinear(inverse, tangent, normal) /
                      EvaluateWaveBilinear(inverse, tangent, tangent));
}
/// The stigmatic connection that diffracts by an edge as an astigmatic leg does paraxially
/// (MakeAstigmaticWaveEdgeConnection in wave_edge_diffraction.cpp): a single edge (isSingleEdge) fits both ends
/// together, a chain fits its source side to its first edge and its receiver side to its last. A stigmatic connection
/// is returned unchanged.
WaveEdgeConnection MakeAstigmaticWaveEdgeConnection(WaveEdgeConnection connection,
                                                    float3 firstBeginWorld,
                                                    float3 firstEndWorld,
                                                    float3 lastBeginWorld,
                                                    float3 lastEndWorld,
                                                    bool isSingleEdge)
{
    if (connection.Astigmatism.IsAstigmatic == false)
        return connection;
    float2 firstFoot;
    float2 firstTangent;
    float3 firstTangentWorld;
    float2 lastFoot;
    float2 lastTangent;
    float3 lastTangentWorld;
    if (TryMeasureAstigmaticEdgeFoot(connection,
                                     firstBeginWorld,
                                     firstEndWorld,
                                     firstFoot,
                                     firstTangent,
                                     firstTangentWorld) == false ||
        TryMeasureAstigmaticEdgeFoot(connection,
                                     lastBeginWorld,
                                     lastEndWorld,
                                     lastFoot,
                                     lastTangent,
                                     lastTangentWorld) == false)
        return connection;
    float3 firstSource = connection.Astigmatism.SourceWorld + float3(firstFoot.x, 0, firstFoot.x);
    float lastRemainingWorld = connection.DistanceWorld - lastFoot.x;
    float3 lastReceiver = connection.Astigmatism.ReceiverWorld + float3(lastRemainingWorld, 0, lastRemainingWorld);
    if ((connection.IsDistantSource == false && IsWaveSymmetricPositive(firstSource) == false) ||
        IsWaveSymmetricPositive(lastReceiver) == false)
        return connection;
    float2 sourceSide = FitAstigmaticWaveSide(firstSource, firstFoot, firstTangent);
    float2 receiverSide = FitAstigmaticWaveSide(lastReceiver, lastFoot, lastTangent);
    if (isSingleEdge == true)
    {
        float3 combined = InvertWaveSymmetric(lastReceiver);
        if (connection.IsDistantSource == false)
            combined += InvertWaveSymmetric(firstSource);
        float2 normal = float2(-firstTangent.y, firstTangent.x);
        float parameterWorld = EvaluateWaveBilinear(InvertWaveSymmetric(combined), normal, normal);
        float shiftWorld = -firstFoot.y * EvaluateWaveBilinear(combined, firstTangent, normal) /
                           EvaluateWaveBilinear(combined, firstTangent, firstTangent);
        sourceSide.y = shiftWorld;
        receiverSide.y = shiftWorld;
        if (connection.IsDistantSource == true)
            receiverSide.x = parameterWorld;
        else
        {
            float inverseReceiver = 1 / parameterWorld - 1 / sourceSide.x;
            if (inverseReceiver <= 0 || IsFiniteBits(inverseReceiver) == false)
                return connection;
            receiverSide.x = 1 / inverseReceiver;
        }
    }
    if (IsFiniteBits(sourceSide.x) == false || IsFiniteBits(sourceSide.y) == false ||
        IsFiniteBits(receiverSide.x) == false || IsFiniteBits(receiverSide.y) == false || receiverSide.x <= 0)
        return connection;
    WaveEdgeConnection result = connection;
    float sourceDepthWorld = connection.IsDistantSource == true ? 0 : firstFoot.x - sourceSide.x;
    if (connection.IsDistantSource == false)
        result.SourceWorld =
            connection.SourceWorld + connection.DirectionWorld * sourceDepthWorld + firstTangentWorld * sourceSide.y;
    float receiverDepthWorld = lastFoot.x + receiverSide.x;
    result.ReceiverWorld =
        connection.SourceWorld + connection.DirectionWorld * receiverDepthWorld + lastTangentWorld * receiverSide.y;
    result.DistanceWorld = receiverDepthWorld - sourceDepthWorld;
    result.LegBeginWorld = connection.LegBeginWorld - sourceDepthWorld;
    result.LegEndWorld = connection.LegEndWorld - sourceDepthWorld;
    return result;
}
/// Start of the incident ray that reaches pointWorld: SourceWorld, or the point's foot on a distant source's plane.
float3 GetWaveIncidentOriginWorld(WaveEdgeConnection connection, float3 pointWorld)
{
    if (connection.IsDistantSource == false)
        return connection.SourceWorld;
    return pointWorld - connection.DirectionWorld * dot(pointWorld - connection.SourceWorld, connection.DirectionWorld);
}
/// Whether the segment from nearWorld past `beginWorld` to farMarginWorld before `endWorld` is clear, ignoring
/// the `excluded` faces.
[noinline] WaveQuery IsWaveSegmentClear(SceneContext scene,
                                        float3 beginWorld,
                                        float3 endWorld,
                                        float nearWorld,
                                        float farMarginWorld,
                                        uint2 excluded,
                                        out bool outIsClear)
{
    outIsClear = true;
    float3 deltaWorld = endWorld - beginWorld;
    float lengthWorld = length(deltaWorld);
    if (lengthWorld - farMarginWorld <= nearWorld)
        return WaveQuery::Ready;
    EllipticalCone ray = (EllipticalCone)0;
    ray.OriginWorld = beginWorld;
    ray.DirectionWorld = deltaWorld / lengthWorld;
    float3 helperWorld =
        abs(ray.DirectionWorld.y) < WAVE_CONNECTION_FRAME_HELPER_COSINE ? float3(0, 1, 0) : float3(1, 0, 0);
    ray.AxisXWorld = normalize(cross(helperWorld, ray.DirectionWorld));
    ray.MinorToMajor = 1;
    ray.NearWorld = nearWorld;
    ray.FarWorld = lengthWorld - farMarginWorld;
    bool isBlocked;
    WaveQuery status = TraceWaveBallistic(scene, ray, excluded, isBlocked);
    outIsClear = isBlocked == false;
    return status;
}
/// Corner of the triangle whose position equals `position` bit for bit, or WAVE_UTD_NO_CORNER.
uint FindUtdCorner(TriangleData triangle, float3 position)
{
    if (all(asuint(triangle.Position0World) == asuint(position)) == true)
        return 0;
    if (all(asuint(triangle.Position1World) == asuint(position)) == true)
        return 1;
    if (all(asuint(triangle.Position2World) == asuint(position)) == true)
        return 2;
    return WAVE_UTD_NO_CORNER;
}
float3 GetUtdCorner(TriangleData triangle, uint corner)
{
    return corner == 0 ? triangle.Position0World : (corner == 1 ? triangle.Position1World : triangle.Position2World);
}
/// Whether the bounds from minimumWorld to maximumWorld hold both ends of an edge (IsWaveEdgeInsideBounds in the CPU
/// oracle). A face's bounds, and so every hierarchy node above it, contain both of its corners exactly, so an edge
/// search descends only into nodes that pass.
bool IsUtdEdgeInsideBounds(float3 minimumWorld, float3 maximumWorld, float3 beginWorld, float3 endWorld)
{
    return any(beginWorld < minimumWorld) == false && any(beginWorld > maximumWorld) == false &&
           any(endWorld < minimumWorld) == false && any(endWorld > maximumWorld) == false;
}
/// Faces of the edge from `beginWorld` to `endWorld` outside `region`; mirrors FindWaveEdgeFacesOutsideRegion. Ready
/// publishes the first face found and the count, capped at two: a count of two means at least two.
[noinline] WaveQuery FindWaveEdgeFacesOutsideRegion(SceneContext scene,
                                                    WaveInteractionRegion region,
                                                    float3 beginWorld,
                                                    float3 endWorld,
                                                    out uint outTriangle,
                                                    out uint outBeginCorner,
                                                    out uint outEndCorner,
                                                    out uint outCount)
{
    outTriangle = WAVE_UTD_NO_TRIANGLE;
    outBeginCorner = 0;
    outEndCorner = 0;
    outCount = 0;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    uint stack[LUDUS_REFERENCE_STACK_SIZE];
    uint stackCount = nodeCount == 0 ? 0 : 1;
    stack[0] = 0;
    while (stackCount > 0 && outCount < WAVE_UTD_MAX_EDGE_FACES)
    {
        uint nodeIndex = stack[--stackCount];
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if (nodeIndex >= nodeCount || node.IsValid == false)
            return WaveQuery::Invalid;
        if (IsUtdEdgeInsideBounds(node.MinimumWorld, node.MaximumWorld, beginWorld, endWorld) == false)
            continue;
        if (node.TriangleCount == 0)
        {
            if (stackCount > LUDUS_REFERENCE_STACK_SIZE - 2)
                return WaveQuery::Invalid;
            stack[stackCount++] = node.Right;
            stack[stackCount++] = node.Left;
            continue;
        }
        for (uint slot = 0; slot < node.TriangleCount && outCount < WAVE_UTD_MAX_EDGE_FACES; ++slot)
        {
            uint triangleIndex = GetGeometryHierarchyTriangle(scene, node.FirstTriangle + slot);
            TriangleData candidate = GetTriangle(scene, triangleIndex);
            if (candidate.IsValid == false)
                return WaveQuery::Invalid;
            bool isInRegion = false;
            for (uint member = 0; member < region.TriangleCount; ++member)
            {
                if (region.Triangles[member] == triangleIndex)
                {
                    isInRegion = true;
                    break;
                }
            }
            if (isInRegion == true)
                continue;
            uint candidateBegin = FindUtdCorner(candidate, beginWorld);
            uint candidateEnd = FindUtdCorner(candidate, endWorld);
            if (candidateBegin == WAVE_UTD_NO_CORNER || candidateEnd == WAVE_UTD_NO_CORNER)
                continue;
            if (outCount == 0)
            {
                outTriangle = triangleIndex;
                outBeginCorner = candidateBegin;
                outEndCorner = candidateEnd;
            }
            ++outCount;
        }
    }
    return WaveQuery::Ready;
}
static const uint WAVE_UTD_MAX_CHAIN_EDGES = LUDUS_WAVE_UTD_MAX_CHAIN_EDGES;
/// Bits of UtdChainCandidates.Corners: two bits per corner index, the face count, then the region ordinal.
static const uint WAVE_UTD_CORNER_BITS = 2;
static const uint WAVE_UTD_CORNER_MASK = 3;
static const uint WAVE_UTD_FACE_COUNT_SHIFT = 8;
static const uint WAVE_UTD_REGION_SHIFT = 16;
/// The candidate edges of one leg of a multiple-edge UTD connection, in region order (UtdChainCandidates in
/// wave_edge_diffraction.cpp): each entry's face triangles, and its corners, face count and region ordinal packed.
/// Edges are rebuilt from the triangles where they are used, which keeps the per-thread table small.
struct UtdChainCandidates
{
    uint2 Triangles[LUDUS_WAVE_UTD_CHAIN_CANDIDATES];
    uint Corners[LUDUS_WAVE_UTD_CHAIN_CANDIDATES];
    uint Count;
    uint CurrentRegion;
    uint RegionCount;
    uint LastRegion;
};
uint GetUtdChainCorner(uint corners, uint face, uint end)
{
    return (corners >> ((2 * face + end) * WAVE_UTD_CORNER_BITS)) & WAVE_UTD_CORNER_MASK;
}
/// The edge of candidate `entry`: its corners on the first face and the unit in-face directions of its faces. Returns
/// false for a degenerate face.
bool TryMakeUtdChainEdge(SceneContext scene, UtdChainCandidates candidates, uint entry, out UtdEdge outEdge)
{
    outEdge = (UtdEdge)0;
    uint corners = candidates.Corners[entry];
    TriangleData first = GetTriangle(scene, candidates.Triangles[entry].x);
    outEdge.BeginWorld = GetUtdCorner(first, GetUtdChainCorner(corners, 0, 0));
    outEdge.EndWorld = GetUtdCorner(first, GetUtdChainCorner(corners, 0, 1));
    outEdge.FaceCount = (corners >> WAVE_UTD_FACE_COUNT_SHIFT) & WAVE_UTD_CORNER_MASK;
    float3 tangent = normalize(outEdge.EndWorld - outEdge.BeginWorld);
    for (uint face = 0; face < outEdge.FaceCount; ++face)
    {
        TriangleData owner =
            GetTriangle(scene, face == 0 ? candidates.Triangles[entry].x : candidates.Triangles[entry].y);
        uint third =
            WAVE_UTD_CORNER_INDEX_SUM - GetUtdChainCorner(corners, face, 0) - GetUtdChainCorner(corners, face, 1);
        float3 offsetWorld = GetUtdCorner(owner, third) - outEdge.BeginWorld;
        float3 inFaceWorld = offsetWorld - tangent * dot(offsetWorld, tangent);
        float inFaceLength = length(inFaceWorld);
        if (inFaceLength <= 0 || IsFiniteBits(inFaceLength) == false)
            return false;
        outEdge.FaceDirectionsWorld[face] = inFaceWorld / inFaceLength;
    }
    return true;
}
/// Record `edge` of `region` as a chain candidate when it is not flat and its segment, clipped to the region's slab,
/// comes within the envelope radius at the slab's deeper clipped end (AddChainCandidate in the CPU oracle). Too many
/// candidates, or candidates in more than LUDUS_WAVE_UTD_MAX_CHAIN_EDGES regions, return Capacity.
WaveQuery AddUtdChainCandidate(SceneContext scene,
                               WaveEdgeConnection connection,
                               WaveInteractionRegion region,
                               UtdEdge edge,
                               uint2 faceTriangles,
                               uint corners,
                               inout UtdChainCandidates inoutCandidates)
{
    if (edge.FaceCount == WAVE_UTD_MAX_EDGE_FACES &&
        dot(edge.FaceDirectionsWorld[0], edge.FaceDirectionsWorld[1]) < LUDUS_WAVE_UTD_FLAT_EDGE_COSINE - 1)
        return WaveQuery::Ready;
    float3 beginOffsetWorld = edge.BeginWorld - connection.SourceWorld;
    float3 endOffsetWorld = edge.EndWorld - connection.SourceWorld;
    float beginDepthWorld = dot(beginOffsetWorld, connection.DirectionWorld);
    float endDepthWorld = dot(endOffsetWorld, connection.DirectionWorld);
    float lowerParameter = 0;
    float upperParameter = 1;
    float depthChangeWorld = endDepthWorld - beginDepthWorld;
    if (depthChangeWorld == 0)
    {
        if (beginDepthWorld < region.Frustum.NearWorld || beginDepthWorld > region.Frustum.FarWorld)
            return WaveQuery::Ready;
    }
    else
    {
        float nearParameter = (region.Frustum.NearWorld - beginDepthWorld) / depthChangeWorld;
        float farParameter = (region.Frustum.FarWorld - beginDepthWorld) / depthChangeWorld;
        lowerParameter = max(lowerParameter, min(nearParameter, farParameter));
        upperParameter = min(upperParameter, max(nearParameter, farParameter));
        if (lowerParameter > upperParameter)
            return WaveQuery::Ready;
    }
    // In the envelope's whitened coordinates its cross-section is a circle; the map is linear along the edge.
    float3 beginRadialWorld =
        WhitenWaveEnvelopeRadial(connection, beginOffsetWorld - connection.DirectionWorld * beginDepthWorld);
    float3 radialChangeWorld =
        WhitenWaveEnvelopeRadial(connection, endOffsetWorld - connection.DirectionWorld * endDepthWorld) -
        beginRadialWorld;
    float radialChangeSquared = dot(radialChangeWorld, radialChangeWorld);
    float closestParameter =
        radialChangeSquared > 0
            ? min(upperParameter, max(lowerParameter, -dot(beginRadialWorld, radialChangeWorld) / radialChangeSquared))
            : lowerParameter;
    float3 closestRadialWorld = beginRadialWorld + radialChangeWorld * closestParameter;
    float deepestWorld =
        max(beginDepthWorld + depthChangeWorld * lowerParameter, beginDepthWorld + depthChangeWorld * upperParameter);
    float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * deepestWorld;
    if (dot(closestRadialWorld, closestRadialWorld) > envelopeRadiusWorld * envelopeRadiusWorld)
        return WaveQuery::Ready;
    // An edge that continues through several regions is one candidate, held by the first.
    for (uint entry = 0; entry < inoutCandidates.Count; ++entry)
    {
        uint entryCorners = inoutCandidates.Corners[entry];
        TriangleData owner = GetTriangle(scene, inoutCandidates.Triangles[entry].x);
        float3 entryBegin = GetUtdCorner(owner, GetUtdChainCorner(entryCorners, 0, 0));
        float3 entryEnd = GetUtdCorner(owner, GetUtdChainCorner(entryCorners, 0, 1));
        bool isSame = all(asuint(entryBegin) == asuint(edge.BeginWorld)) == true &&
                      all(asuint(entryEnd) == asuint(edge.EndWorld)) == true;
        bool isReversed = all(asuint(entryBegin) == asuint(edge.EndWorld)) == true &&
                          all(asuint(entryEnd) == asuint(edge.BeginWorld)) == true;
        if (isSame == true || isReversed == true)
            return WaveQuery::Ready;
    }
    if (inoutCandidates.Count == 0 || inoutCandidates.LastRegion != inoutCandidates.CurrentRegion)
    {
        ++inoutCandidates.RegionCount;
        inoutCandidates.LastRegion = inoutCandidates.CurrentRegion;
    }
    if (inoutCandidates.Count == LUDUS_WAVE_UTD_CHAIN_CANDIDATES ||
        inoutCandidates.RegionCount > LUDUS_WAVE_UTD_MAX_CHAIN_EDGES)
        return WaveQuery::Capacity;
    inoutCandidates.Triangles[inoutCandidates.Count] = faceTriangles;
    inoutCandidates.Corners[inoutCandidates.Count] = corners | (edge.FaceCount << WAVE_UTD_FACE_COUNT_SHIFT) |
                                                     (inoutCandidates.CurrentRegion << WAVE_UTD_REGION_SHIFT);
    ++inoutCandidates.Count;
    return WaveQuery::Ready;
}
/// Add the diffracted fields of the edges in `region` whose diffraction points lie in its slab and envelope, and with
/// isCollecting record its chain candidates. With isConducting, edges whose covered faces all conduct
/// (IsWaveTriangleConducting) add their reflection terms to inoutAnisotropy.
WaveQuery AddUtdRegionEdgeFields(SceneContext scene,
                                 WaveEdgeConnection connection,
                                 WaveInteractionRegion region,
                                 bool isCollecting,
                                 inout UtdChainCandidates inoutCandidates,
                                 bool isRecordingTerms,
                                 inout WaveSamplingTerms inoutTerms,
                                 inout float2 inoutField,
                                 bool isConducting,
                                 inout WaveJonesAnisotropy inoutAnisotropy)
{
    for (uint slot = 0; slot < region.TriangleCount; ++slot)
    {
        TriangleData triangle = GetTriangle(scene, region.Triangles[slot]);
        for (uint corner = 0; corner < WAVE_UTD_TRIANGLE_CORNERS; ++corner)
        {
            uint endCorner = (corner + 1) % WAVE_UTD_TRIANGLE_CORNERS;
            float3 beginWorld = GetUtdCorner(triangle, corner);
            float3 endWorld = GetUtdCorner(triangle, endCorner);
            if (all(asuint(beginWorld) == asuint(endWorld)) == true)
                continue;
            uint faceTriangles[WAVE_UTD_MAX_EDGE_FACES] = {region.Triangles[slot], WAVE_UTD_NO_TRIANGLE};
            uint faceBegins[WAVE_UTD_MAX_EDGE_FACES] = {corner, 0};
            uint faceEnds[WAVE_UTD_MAX_EDGE_FACES] = {endCorner, 0};
            uint faceCount = 1;
            bool isVisitedElsewhere = false;
            for (uint other = 0; other < region.TriangleCount; ++other)
            {
                if (other == slot)
                    continue;
                TriangleData candidate = GetTriangle(scene, region.Triangles[other]);
                uint candidateBegin = FindUtdCorner(candidate, beginWorld);
                uint candidateEnd = FindUtdCorner(candidate, endWorld);
                if (candidateBegin == WAVE_UTD_NO_CORNER || candidateEnd == WAVE_UTD_NO_CORNER)
                    continue;
                if (other < slot || faceCount == WAVE_UTD_MAX_EDGE_FACES)
                {
                    isVisitedElsewhere = true;
                    break;
                }
                faceTriangles[faceCount] = region.Triangles[other];
                faceBegins[faceCount] = candidateBegin;
                faceEnds[faceCount] = candidateEnd;
                ++faceCount;
            }
            if (isVisitedElsewhere == true)
                continue;
            float3 edgeWorld = endWorld - beginWorld;
            float lengthWorld = length(edgeWorld);
            float3 tangent = edgeWorld / lengthWorld;
            UtdEdge edge = (UtdEdge)0;
            edge.BeginWorld = beginWorld;
            edge.EndWorld = endWorld;
            bool isDegenerate = false;
            for (uint face = 0; face < faceCount; ++face)
            {
                TriangleData owner = GetTriangle(scene, faceTriangles[face]);
                uint third = WAVE_UTD_CORNER_INDEX_SUM - faceBegins[face] - faceEnds[face];
                float3 offsetWorld = GetUtdCorner(owner, third) - beginWorld;
                float3 inFaceWorld = offsetWorld - tangent * dot(offsetWorld, tangent);
                float inFaceLength = length(inFaceWorld);
                if (inFaceLength <= 0 || IsFiniteBits(inFaceLength) == false)
                {
                    isDegenerate = true;
                    break;
                }
                edge.FaceDirectionsWorld[face] = inFaceWorld / inFaceLength;
            }
            if (isDegenerate == true)
                continue;
            edge.FaceCount = faceCount;
            if (isCollecting == true)
            {
                uint corners = faceBegins[0] | (faceEnds[0] << WAVE_UTD_CORNER_BITS) |
                               (faceBegins[1] << (2 * WAVE_UTD_CORNER_BITS)) |
                               (faceEnds[1] << (3 * WAVE_UTD_CORNER_BITS));
                WaveQuery candidateStatus = AddUtdChainCandidate(scene,
                                                                 connection,
                                                                 region,
                                                                 edge,
                                                                 uint2(faceTriangles[0], faceTriangles[1]),
                                                                 corners,
                                                                 inoutCandidates);
                if (candidateStatus != WaveQuery::Ready)
                    return candidateStatus;
            }
            // An astigmatic leg diffracts as its paraxially equivalent stigmatic connection for this edge.
            WaveEdgeConnection rays =
                MakeAstigmaticWaveEdgeConnection(connection, beginWorld, endWorld, beginWorld, endWorld, true);
            UtdEdgeField diffracted = EvaluateUtdIncidentEdgeField(edge,
                                                                   rays.SourceWorld,
                                                                   rays.DirectionWorld,
                                                                   rays.IsDistantSource,
                                                                   rays.ReceiverWorld,
                                                                   rays.WavelengthWorld);
            if (diffracted.IsDiffracting == false)
                continue;
            float3 pointOffsetWorld = diffracted.PointWorld - connection.SourceWorld;
            float axialWorld = dot(pointOffsetWorld, connection.DirectionWorld);
            float3 radialWorld = pointOffsetWorld - connection.DirectionWorld * axialWorld;
            float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * axialWorld;
            if (axialWorld < region.Frustum.NearWorld || axialWorld > region.Frustum.FarWorld ||
                IsInsideWaveEdgeEnvelope(connection, radialWorld, envelopeRadiusWorld) == false)
                continue;
            float edgeCoordinate = dot(diffracted.PointWorld - beginWorld, tangent) / lengthWorld;
            UtdEdge covered = edge;
            covered.FaceCount = 0;
            // The conducting model diffracts an edge as conducting when every face that bounds it there conducts.
            bool isEdgeConducting = isConducting;
            for (uint face = 0; face < faceCount; ++face)
            {
                float3 weights = float3(0);
                weights[faceBegins[face]] = 1 - edgeCoordinate;
                weights[faceEnds[face]] = edgeCoordinate;
                if (IsWaveTriangleCovered(scene, faceTriangles[face], weights.yz) == true)
                {
                    covered.FaceDirectionsWorld[covered.FaceCount] = edge.FaceDirectionsWorld[face];
                    ++covered.FaceCount;
                    isEdgeConducting =
                        isEdgeConducting == true && IsWaveTriangleConducting(scene, faceTriangles[face]) == true;
                }
            }
            if (covered.FaceCount == 0)
                continue;
            if (covered.FaceCount != edge.FaceCount || isEdgeConducting == true)
            {
                diffracted = EvaluateUtdIncidentEdgeBoundaryField(covered,
                                                                  rays.SourceWorld,
                                                                  rays.DirectionWorld,
                                                                  rays.IsDistantSource,
                                                                  rays.ReceiverWorld,
                                                                  rays.WavelengthWorld,
                                                                  isEdgeConducting);
                if (diffracted.IsDiffracting == false)
                    continue;
            }
            uint2 excluded = uint2(faceTriangles[0], faceTriangles[1]);
            // Past an interface event the source is virtual: test the incident and diffracted rays within the leg. A
            // distant source's incident ray runs parallel to the axis from its source plane.
            float3 incidentOriginWorld = GetWaveIncidentOriginWorld(rays, diffracted.PointWorld);
            float3 incidentWorld = diffracted.PointWorld - incidentOriginWorld;
            float3 diffractedWorld = rays.ReceiverWorld - diffracted.PointWorld;
            float incidentAxialWorld = dot(incidentWorld, rays.DirectionWorld);
            float diffractedAxialWorld = dot(diffractedWorld, rays.DirectionWorld);
            float beyondLegWorld = rays.DistanceWorld - rays.LegEndWorld;
            if ((rays.LegBeginWorld > 0 && incidentAxialWorld <= 0) ||
                (beyondLegWorld > 0 && diffractedAxialWorld <= 0))
                continue;
            float incidentNearWorld =
                rays.LegBeginWorld > 0
                    ? rays.EndpointEscapeWorld + rays.LegBeginWorld * length(incidentWorld) / incidentAxialWorld
                    : rays.EndpointEscapeWorld;
            float diffractedMarginWorld =
                beyondLegWorld > 0
                    ? rays.EndpointEscapeWorld + beyondLegWorld * length(diffractedWorld) / diffractedAxialWorld
                    : rays.EndpointEscapeWorld;
            bool isIncidentClear;
            WaveQuery status = IsWaveSegmentClear(scene,
                                                  incidentOriginWorld,
                                                  diffracted.PointWorld,
                                                  incidentNearWorld,
                                                  0,
                                                  excluded,
                                                  isIncidentClear);
            if (status != WaveQuery::Ready)
                return status;
            if (isIncidentClear == false)
                continue;
            bool isDiffractedClear;
            status = IsWaveSegmentClear(scene,
                                        diffracted.PointWorld,
                                        rays.ReceiverWorld,
                                        0,
                                        diffractedMarginWorld,
                                        excluded,
                                        isDiffractedClear);
            if (status != WaveQuery::Ready)
                return status;
            if (isDiffractedClear == true)
            {
                inoutField += diffracted.Field;
                if (isEdgeConducting == true)
                {
                    // -R (cos 2 psi Z + sin 2 psi X): soft F - R along the edge's projection, hard F + R across it.
                    float2 orientation = MeasureWaveEdgeOrientation(connection, tangent);
                    inoutAnisotropy.Linear -= diffracted.ReflectionField * orientation.x;
                    inoutAnisotropy.Diagonal -= diffracted.ReflectionField * orientation.y;
                }
                if (isRecordingTerms == true)
                    AddWaveSamplingTerm(inoutTerms, diffracted.Field, diffracted.PointWorld);
            }
        }
    }
    return WaveQuery::Ready;
}
/// The field of the candidates `chosen` (count of them, in increasing region order) diffracting in a row along
/// `connection`, added when every point lies in the envelope at increasing depth, every face it needs is covered there
/// and every segment is clear: SolveUtdChainPoints, ComposeUtdChainField and AddUtdChainSequenceField of the CPU
/// oracle in one function, so that no array crosses a call.
WaveQuery AddUtdChainSequenceField(SceneContext scene,
                                   WaveEdgeConnection connection,
                                   UtdChainCandidates candidates,
                                   uint3 chosen,
                                   uint count,
                                   inout float2 inoutField,
                                   bool isConducting,
                                   inout WaveJonesAnisotropy inoutAnisotropy)
{
    UtdEdge edges[WAVE_UTD_MAX_CHAIN_EDGES];
    float3 tangents[WAVE_UTD_MAX_CHAIN_EDGES];
    float lengths[WAVE_UTD_MAX_CHAIN_EDGES];
    float along[WAVE_UTD_MAX_CHAIN_EDGES];
    for (uint index = 0; index < count; ++index)
    {
        if (TryMakeUtdChainEdge(scene, candidates, chosen[index], edges[index]) == false)
            return WaveQuery::Ready;
    }
    // An astigmatic leg's chain takes its source side from the first edge and its receiver side from the last.
    WaveEdgeConnection rays = MakeAstigmaticWaveEdgeConnection(connection,
                                                               edges[0].BeginWorld,
                                                               edges[0].EndWorld,
                                                               edges[count - 1].BeginWorld,
                                                               edges[count - 1].EndWorld,
                                                               false);
    float3 sourceWorld = rays.SourceWorld;
    float3 receiverWorld = rays.ReceiverWorld;
    bool isPlaneWave = connection.IsDistantSource;
    float3 axisWorld = isPlaneWave == true ? connection.DirectionWorld : normalize(receiverWorld - sourceWorld);
    for (uint index = 0; index < count; ++index)
    {
        float3 edgeWorld = edges[index].EndWorld - edges[index].BeginWorld;
        lengths[index] = length(edgeWorld);
        tangents[index] = edgeWorld / lengths[index];
        // The point of the edge line closest to the line through the receiver along the axis.
        float3 offsetWorld = edges[index].BeginWorld - receiverWorld;
        float cosine = dot(tangents[index], axisWorld);
        float tangentOffset = dot(tangents[index], offsetWorld);
        float axisOffset = dot(axisWorld, offsetWorld);
        float sineSquared = 1 - cosine * cosine;
        along[index] = sineSquared > 0 ? (cosine * axisOffset - tangentOffset) / sineSquared : -tangentOffset;
    }
    // Newton's method on the convex path length; segment j runs from point j - 1 (the source) to point j (the
    // receiver).
    float stepToleranceWorld =
        max(LUDUS_WAVE_UTD_CHAIN_STEP_WAVELENGTHS * connection.WavelengthWorld, connection.RoundoffWorld);
    bool isConverged = false;
    for (uint step = 0; step < LUDUS_WAVE_UTD_CHAIN_NEWTON_STEPS && isConverged == false; ++step)
    {
        float gradient[WAVE_UTD_MAX_CHAIN_EDGES] = {0, 0, 0};
        float diagonal[WAVE_UTD_MAX_CHAIN_EDGES] = {0, 0, 0};
        float off[WAVE_UTD_MAX_CHAIN_EDGES] = {0, 0, 0};
        if (isPlaneWave == true)
            gradient[0] += dot(connection.DirectionWorld, tangents[0]);
        for (uint segment = isPlaneWave == true ? 1 : 0; segment <= count; ++segment)
        {
            bool hasBegin = segment > 0;
            bool hasEnd = segment < count;
            float3 beginWorld = hasBegin == true
                                    ? edges[segment - 1].BeginWorld + tangents[segment - 1] * along[segment - 1]
                                    : sourceWorld;
            float3 endWorld =
                hasEnd == true ? edges[segment].BeginWorld + tangents[segment] * along[segment] : receiverWorld;
            float3 deltaWorld = endWorld - beginWorld;
            float lengthWorld = length(deltaWorld);
            if (lengthWorld <= 0 || IsFiniteBits(lengthWorld) == false)
                return WaveQuery::Ready;
            float3 direction = deltaWorld / lengthWorld;
            float beginCosine = 0;
            float endCosine = 0;
            if (hasBegin == true)
            {
                beginCosine = dot(direction, tangents[segment - 1]);
                gradient[segment - 1] -= beginCosine;
                diagonal[segment - 1] += (1 - beginCosine * beginCosine) / lengthWorld;
            }
            if (hasEnd == true)
            {
                endCosine = dot(direction, tangents[segment]);
                gradient[segment] += endCosine;
                diagonal[segment] += (1 - endCosine * endCosine) / lengthWorld;
            }
            if (hasBegin == true && hasEnd == true)
                off[segment - 1] -=
                    (dot(tangents[segment - 1], tangents[segment]) - beginCosine * endCosine) / lengthWorld;
        }
        // Solve the tridiagonal Newton system for -gradient in place.
        float ratio[WAVE_UTD_MAX_CHAIN_EDGES] = {0, 0, 0};
        float pivot = diagonal[0];
        if (pivot <= 0 || IsFiniteBits(pivot) == false)
            return WaveQuery::Ready;
        ratio[0] = off[0] / pivot;
        gradient[0] = -gradient[0] / pivot;
        for (uint index = 1; index < count; ++index)
        {
            pivot = diagonal[index] - off[index - 1] * ratio[index - 1];
            if (pivot <= 0 || IsFiniteBits(pivot) == false)
                return WaveQuery::Ready;
            ratio[index] = off[index] / pivot;
            gradient[index] = (-gradient[index] - off[index - 1] * gradient[index - 1]) / pivot;
        }
        for (uint index = count - 1; index > 0; --index)
            gradient[index - 1] -= ratio[index - 1] * gradient[index];
        float largestStepWorld = 0;
        for (uint index = 0; index < count; ++index)
        {
            // Steps longer than the edge cannot end inside it; clamping them keeps far starts finite.
            float stepWorld = clamp(gradient[index], -lengths[index], lengths[index]);
            along[index] += stepWorld;
            largestStepWorld = max(largestStepWorld, abs(stepWorld));
        }
        isConverged = largestStepWorld <= stepToleranceWorld;
    }
    if (isConverged == false)
        return WaveQuery::Ready;
    // Points inside their edges and the envelope at increasing depth; faces transparent at a point do not bound it.
    float3 points[WAVE_UTD_MAX_CHAIN_EDGES];
    bool isEdgeConducting[WAVE_UTD_MAX_CHAIN_EDGES] = {false, false, false};
    bool isAnyConducting = false;
    float previousDepthWorld = 0;
    for (uint index = 0; index < count; ++index)
    {
        if (along[index] <= 0 || along[index] >= lengths[index] || IsFiniteBits(along[index]) == false)
            return WaveQuery::Ready;
        points[index] = edges[index].BeginWorld + tangents[index] * along[index];
        float3 pointOffsetWorld = points[index] - connection.SourceWorld;
        float depthWorld = dot(pointOffsetWorld, connection.DirectionWorld);
        float3 radialWorld = pointOffsetWorld - connection.DirectionWorld * depthWorld;
        float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + connection.EnvelopeSlope * depthWorld;
        if (depthWorld <= previousDepthWorld || depthWorld >= connection.DistanceWorld ||
            IsInsideWaveEdgeEnvelope(connection, radialWorld, envelopeRadiusWorld) == false)
            return WaveQuery::Ready;
        previousDepthWorld = depthWorld;
        float edgeCoordinate = along[index] / lengths[index];
        uint corners = candidates.Corners[chosen[index]];
        uint faceCount = edges[index].FaceCount;
        edges[index].FaceCount = 0;
        // The conducting model diffracts an edge as conducting when every face that bounds it there conducts.
        isEdgeConducting[index] = isConducting;
        for (uint face = 0; face < faceCount; ++face)
        {
            float3 weights = float3(0);
            weights[GetUtdChainCorner(corners, face, 0)] = 1 - edgeCoordinate;
            weights[GetUtdChainCorner(corners, face, 1)] = edgeCoordinate;
            uint triangle = face == 0 ? candidates.Triangles[chosen[index]].x : candidates.Triangles[chosen[index]].y;
            if (IsWaveTriangleCovered(scene, triangle, weights.yz) == true)
            {
                edges[index].FaceDirectionsWorld[edges[index].FaceCount] = edges[index].FaceDirectionsWorld[face];
                ++edges[index].FaceCount;
                isEdgeConducting[index] =
                    isEdgeConducting[index] == true && IsWaveTriangleConducting(scene, triangle) == true;
            }
        }
        if (edges[index].FaceCount == 0)
            return WaveQuery::Ready;
        isAnyConducting = isAnyConducting == true || isEdgeConducting[index] == true;
    }
    // The cascade (ComposeUtdChainField in the CPU oracle): each edge's coefficient over the spreading of its incident
    // wave, whose curvatures each edge's diffraction carries to the next, and the slope terms of adjacent edges.
    float amplitude = 1;
    if (isPlaneWave == false)
        amplitude = length(receiverWorld - sourceWorld);
    float pathDifferenceWorld = 0;
    float2 coefficients[WAVE_UTD_MAX_CHAIN_EDGES];
    float2 slopes[WAVE_UTD_MAX_CHAIN_EDGES];
    // A conducting edge's reflection field and its derivative with respect to the angle sum.
    float2 reflections[WAVE_UTD_MAX_CHAIN_EDGES];
    float2 reflectionSlopes[WAVE_UTD_MAX_CHAIN_EDGES];
    float3 sourceDirections[WAVE_UTD_MAX_CHAIN_EDGES];
    float3 receiverDirections[WAVE_UTD_MAX_CHAIN_EDGES];
    float sourceRadii[WAVE_UTD_MAX_CHAIN_EDGES] = {0, 0, 0};
    float receiverRadii[WAVE_UTD_MAX_CHAIN_EDGES];
    float firstCurvature = 0;
    float secondCurvature = 0;
    float edgePlaneCurvature = 0;
    float3 incidentDirection = connection.DirectionWorld;
    float previousDistanceWorld = 0;
    for (uint index = 0; index < count; ++index)
    {
        float3 tangent = tangents[index];
        if (index == 0 && isPlaneWave == false)
        {
            float3 incidentWorld = points[0] - sourceWorld;
            float incidentLengthWorld = length(incidentWorld);
            incidentDirection = incidentWorld / incidentLengthWorld;
            amplitude /= incidentLengthWorld;
            float alongAxis = dot(incidentWorld, axisWorld);
            float3 acrossWorld = incidentWorld - axisWorld * alongAxis;
            pathDifferenceWorld += dot(acrossWorld, acrossWorld) / (incidentLengthWorld + alongAxis);
            firstCurvature = 1 / incidentLengthWorld;
            secondCurvature = firstCurvature;
            edgePlaneCurvature = firstCurvature;
        }
        else if (index > 0)
        {
            float3 acrossCone = cross(tangents[index - 1], incidentDirection);
            float acrossLength = length(acrossCone);
            float3 inPlane = tangent - incidentDirection * dot(tangent, incidentDirection);
            float inPlaneLength = length(inPlane);
            if (acrossLength <= 0 || inPlaneLength <= 0)
                return WaveQuery::Ready;
            float coneCurvature = 1 / previousDistanceWorld;
            float planeCurvature = edgePlaneCurvature / (1 + edgePlaneCurvature * previousDistanceWorld);
            float projection = dot(inPlane, acrossCone) / (inPlaneLength * acrossLength);
            firstCurvature = planeCurvature;
            secondCurvature = coneCurvature;
            edgePlaneCurvature = planeCurvature + (coneCurvature - planeCurvature) * projection * projection;
        }
        float3 nextWorld = index + 1 < count ? points[index + 1] : receiverWorld;
        float3 diffractedWorld = nextWorld - points[index];
        float diffractedLengthWorld = length(diffractedWorld);
        if (diffractedLengthWorld <= 0)
            return WaveQuery::Ready;
        float3 diffractedDirection = diffractedWorld / diffractedLengthWorld;
        float3 sourceRadial = tangent * dot(incidentDirection, tangent) - incidentDirection;
        float3 receiverRadial = diffractedDirection - tangent * dot(diffractedDirection, tangent);
        float sineIncidence = length(sourceRadial);
        float receiverSine = length(receiverRadial);
        if (sineIncidence <= 0 || receiverSine <= 0)
            return WaveQuery::Ready;
        float firstSpread = 1 + firstCurvature * diffractedLengthWorld;
        float secondSpread = 1 + secondCurvature * diffractedLengthWorld;
        sourceDirections[index] = sourceRadial / sineIncidence;
        receiverDirections[index] = receiverRadial / receiverSine;
        float distanceParameterWorld = diffractedLengthWorld * sineIncidence * sineIncidence *
                                       (1 + edgePlaneCurvature * diffractedLengthWorld) / (firstSpread * secondSpread);
        UtdEdgeField coefficient = ComposeUtdEdgeField(edges[index],
                                                       tangent,
                                                       sourceDirections[index],
                                                       receiverDirections[index],
                                                       along[index],
                                                       distanceParameterWorld,
                                                       0,
                                                       1,
                                                       connection.WavelengthWorld,
                                                       true,
                                                       isEdgeConducting[index],
                                                       slopes[index],
                                                       reflectionSlopes[index]);
        if (coefficient.IsDiffracting == false)
            return WaveQuery::Ready;
        coefficients[index] = coefficient.Field;
        reflections[index] = coefficient.ReflectionField;
        receiverRadii[index] = diffractedLengthWorld * receiverSine;
        if (index > 0)
            sourceRadii[index] = previousDistanceWorld * sineIncidence;
        amplitude /= sqrt(firstSpread * secondSpread);
        float alongAxis = dot(diffractedWorld, axisWorld);
        float3 acrossWorld = diffractedWorld - axisWorld * alongAxis;
        pathDifferenceWorld += dot(acrossWorld, acrossWorld) / (diffractedLengthWorld + alongAxis);
        incidentDirection = diffractedDirection;
        previousDistanceWorld = diffractedLengthWorld;
    }
    float2 chainCoefficient = float2(1, 0);
    for (uint index = 0; index < count; ++index)
        chainCoefficient = MultiplyWaveField(chainCoefficient, coefficients[index]);
    // Conducting edges: each edge is F I - R K with K = cos 2 psi Z + sin 2 psi X, the chain is the product from the
    // source, and a slope pair replaces M_{j+1} M_j by (slope_{j+1} I + reflectionSlope_{j+1} K_{j+1}) (slope_j I -
    // reflectionSlope_j K_j) (ComposeUtdChainField in the CPU oracle).
    WaveJonesMatrix matrices[WAVE_UTD_MAX_CHAIN_EDGES];
    float2 orientations[WAVE_UTD_MAX_CHAIN_EDGES];
    WaveJonesMatrix chainMatrix = (WaveJonesMatrix)0;
    chainMatrix.Isotropic = float2(1, 0);
    if (isAnyConducting == true)
    {
        for (uint index = 0; index < count; ++index)
        {
            orientations[index] = MeasureWaveEdgeOrientation(connection, tangents[index]);
            matrices[index].Isotropic = coefficients[index];
            matrices[index].Linear = -reflections[index] * orientations[index].x;
            matrices[index].Diagonal = -reflections[index] * orientations[index].y;
            matrices[index].Rotation = float2(0);
            chainMatrix = MultiplyWaveJones(matrices[index], chainMatrix);
        }
    }
    float wavenumber = 2 * PI / connection.WavelengthWorld;
    for (uint index = 0; index + 1 < count; ++index)
    {
        float3 rayWorld = points[index + 1] - points[index];
        float rayLengthWorld = length(rayWorld);
        float3 across = cross(rayWorld / rayLengthWorld, tangents[index + 1]);
        float acrossLength = length(across);
        if (acrossLength <= 0)
            return WaveQuery::Ready;
        float3 normal = across / acrossLength;
        float receiverTurn = dot(cross(tangents[index], receiverDirections[index]), normal) / receiverRadii[index];
        float sourceTurn =
            -dot(cross(tangents[index + 1], sourceDirections[index + 1]), normal) / sourceRadii[index + 1];
        if (isAnyConducting == true)
        {
            WaveJonesMatrix receiverSlope;
            receiverSlope.Isotropic = slopes[index];
            receiverSlope.Linear = -reflectionSlopes[index] * orientations[index].x;
            receiverSlope.Diagonal = -reflectionSlopes[index] * orientations[index].y;
            receiverSlope.Rotation = float2(0);
            WaveJonesMatrix sourceSlope;
            sourceSlope.Isotropic = slopes[index + 1];
            sourceSlope.Linear = reflectionSlopes[index + 1] * orientations[index + 1].x;
            sourceSlope.Diagonal = reflectionSlopes[index + 1] * orientations[index + 1].y;
            sourceSlope.Rotation = float2(0);
            WaveJonesMatrix pairMatrix = MultiplyWaveJones(sourceSlope, receiverSlope);
            // -i s receiverTurn sourceTurn / k.
            float pairScale = rayLengthWorld * receiverTurn * sourceTurn / wavenumber;
            pairMatrix.Isotropic = float2(pairMatrix.Isotropic.y, -pairMatrix.Isotropic.x) * pairScale;
            pairMatrix.Linear = float2(pairMatrix.Linear.y, -pairMatrix.Linear.x) * pairScale;
            pairMatrix.Diagonal = float2(pairMatrix.Diagonal.y, -pairMatrix.Diagonal.x) * pairScale;
            pairMatrix.Rotation = float2(pairMatrix.Rotation.y, -pairMatrix.Rotation.x) * pairScale;
            // M_m ... M_{j+2} P M_{j-1} ... M_1.
            for (uint other = 0; other < index; ++other)
                pairMatrix = MultiplyWaveJones(pairMatrix, matrices[index - 1 - other]);
            for (uint other = index + 2; other < count; ++other)
                pairMatrix = MultiplyWaveJones(matrices[other], pairMatrix);
            chainMatrix.Isotropic += pairMatrix.Isotropic;
            chainMatrix.Linear += pairMatrix.Linear;
            chainMatrix.Diagonal += pairMatrix.Diagonal;
            chainMatrix.Rotation += pairMatrix.Rotation;
            continue;
        }
        float2 pair = MultiplyWaveField(slopes[index], slopes[index + 1]);
        // -(s / ik) (slope_j receiverTurn) (-slope_{j+1} sourceTurn).
        pair = float2(pair.y, -pair.x) * (rayLengthWorld * receiverTurn * sourceTurn / wavenumber);
        for (uint other = 0; other < count; ++other)
        {
            if (other != index && other != index + 1)
                pair = MultiplyWaveField(pair, coefficients[other]);
        }
        chainCoefficient += pair;
    }
    float cycles = pathDifferenceWorld / connection.WavelengthWorld;
    float2 delay = MakeWavePhase(-2 * PI * (cycles - floor(cycles)));
    float2 field = MultiplyWaveField(chainCoefficient * amplitude, delay);
    WaveJonesAnisotropy anisotropy = (WaveJonesAnisotropy)0;
    if (isAnyConducting == true)
    {
        field = MultiplyWaveField(chainMatrix.Isotropic * amplitude, delay);
        anisotropy.Linear = MultiplyWaveField(chainMatrix.Linear * amplitude, delay);
        anisotropy.Diagonal = MultiplyWaveField(chainMatrix.Diagonal * amplitude, delay);
        anisotropy.Rotation = MultiplyWaveField(chainMatrix.Rotation * amplitude, delay);
        if (IsFiniteBits(anisotropy.Linear.x) == false || IsFiniteBits(anisotropy.Linear.y) == false ||
            IsFiniteBits(anisotropy.Diagonal.x) == false || IsFiniteBits(anisotropy.Diagonal.y) == false ||
            IsFiniteBits(anisotropy.Rotation.x) == false || IsFiniteBits(anisotropy.Rotation.y) == false)
            return WaveQuery::Ready;
    }
    if (IsFiniteBits(field.x) == false || IsFiniteBits(field.y) == false)
        return WaveQuery::Ready;
    // Segments: the incident ray to the first point, each pair of points split at the middle so that each half
    // ignores the faces of the edge it touches, and the last point to the receiver.
    float3 firstWorld = points[0];
    float3 lastWorld = points[count - 1];
    float3 incidentOriginWorld = GetWaveIncidentOriginWorld(rays, firstWorld);
    float3 incidentWorld = firstWorld - incidentOriginWorld;
    float3 diffractedWorld = receiverWorld - lastWorld;
    float incidentAxialWorld = dot(incidentWorld, rays.DirectionWorld);
    float diffractedAxialWorld = dot(diffractedWorld, rays.DirectionWorld);
    float beyondLegWorld = rays.DistanceWorld - rays.LegEndWorld;
    if ((rays.LegBeginWorld > 0 && incidentAxialWorld <= 0) || (beyondLegWorld > 0 && diffractedAxialWorld <= 0))
        return WaveQuery::Ready;
    float incidentNearWorld =
        rays.LegBeginWorld > 0
            ? rays.EndpointEscapeWorld + rays.LegBeginWorld * length(incidentWorld) / incidentAxialWorld
            : rays.EndpointEscapeWorld;
    float diffractedMarginWorld =
        beyondLegWorld > 0 ? rays.EndpointEscapeWorld + beyondLegWorld * length(diffractedWorld) / diffractedAxialWorld
                           : rays.EndpointEscapeWorld;
    for (uint segment = 0; segment <= 2 * count - 1; ++segment)
    {
        uint pointIndex = segment / 2;
        uint2 excluded = candidates.Triangles[chosen[pointIndex]];
        float3 pointWorld = points[pointIndex];
        float3 beginWorld = pointWorld;
        float3 endWorld = receiverWorld;
        float nearWorld = 0;
        float marginWorld = 0;
        if (segment % 2 == 0)
        {
            beginWorld = pointIndex == 0 ? incidentOriginWorld : (points[pointIndex - 1] + pointWorld) * 0.5;
            endWorld = pointWorld;
            nearWorld = pointIndex == 0 ? incidentNearWorld : 0;
        }
        else if (pointIndex + 1 < count)
        {
            endWorld = (pointWorld + points[pointIndex + 1]) * 0.5;
        }
        else
        {
            marginWorld = diffractedMarginWorld;
        }
        bool isClear;
        WaveQuery status = IsWaveSegmentClear(scene, beginWorld, endWorld, nearWorld, marginWorld, excluded, isClear);
        if (status != WaveQuery::Ready)
            return status;
        if (isClear == false)
            return WaveQuery::Ready;
    }
    inoutField += field;
    inoutAnisotropy.Linear += anisotropy.Linear;
    inoutAnisotropy.Diagonal += anisotropy.Diagonal;
    inoutAnisotropy.Rotation += anisotropy.Rotation;
    return WaveQuery::Ready;
}
/// Add the fields of every chain of two to LUDUS_WAVE_UTD_MAX_CHAIN_EDGES candidates in strictly increasing region
/// order (AddUtdChainFields in the CPU oracle), visiting the increasing index combinations in lexicographic order.
WaveQuery AddUtdChainFields(SceneContext scene,
                            WaveEdgeConnection connection,
                            UtdChainCandidates candidates,
                            inout float2 inoutField,
                            bool isConducting,
                            inout WaveJonesAnisotropy inoutAnisotropy)
{
    uint longest = min(WAVE_UTD_MAX_CHAIN_EDGES, candidates.Count);
    for (uint count = 2; count <= longest; ++count)
    {
        uint3 chosen = uint3(0, 1, 2);
        bool hasNext = true;
        while (hasNext == true)
        {
            bool isOrdered = true;
            for (uint index = 1; index < count; ++index)
                isOrdered = isOrdered == true && (candidates.Corners[chosen[index]] >> WAVE_UTD_REGION_SHIFT) >
                                                     (candidates.Corners[chosen[index - 1]] >> WAVE_UTD_REGION_SHIFT);
            if (isOrdered == true)
            {
                WaveQuery status = AddUtdChainSequenceField(scene,
                                                            connection,
                                                            candidates,
                                                            chosen,
                                                            count,
                                                            inoutField,
                                                            isConducting,
                                                            inoutAnisotropy);
                if (status != WaveQuery::Ready)
                    return status;
            }
            hasNext = false;
            for (uint position = count; position > 0 && hasNext == false; --position)
            {
                uint index = position - 1;
                if (chosen[index] < candidates.Count - count + index)
                {
                    ++chosen[index];
                    for (uint later = index + 1; later < count; ++later)
                        chosen[later] = chosen[later - 1] + 1;
                    hasNext = true;
                }
            }
        }
    }
    return WaveQuery::Ready;
}
#include "wave_fraunhofer_diffraction.slang"
