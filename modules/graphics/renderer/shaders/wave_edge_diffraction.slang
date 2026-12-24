// Generated from wave_edge_diffraction.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU UTD connection operator; included by wave_connection.slang. See wave_edge_diffraction.cpp for the declared
// field, attribution (Steinberg and Pharr 2026, Section 5.2.2; Kouyoumjian and Pathak 1974) and limits. Edge
// enumeration, coverage, visibility and coherent accumulation execute here on the GPU, mirroring the CPU oracle.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_sampling.slang"
#include "wave_utd_edge.slang"
#include "wave_fraunhofer_diffraction.slang"
typealias LudusWaveEdgeDiffractionArray142 = float3[2];
typealias LudusWaveEdgeDiffractionArray159 = uint[2];
typealias LudusWaveEdgeDiffractionArray162 = float[3];
typealias LudusWaveEdgeDiffractionArray163 = bool[3];
EllipticalCone LudusWaveEdgeDiffractionZero0()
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
LudusWaveEdgeDiffractionArray142 LudusWaveEdgeDiffractionZero1()
{
    LudusWaveEdgeDiffractionArray142 value;
    for (uint i = 0u; i < 2u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
UtdEdge LudusWaveEdgeDiffractionZero2()
{
    UtdEdge value;
    value.BeginWorld = float3(0.0f);
    value.EndWorld = float3(0.0f);
    value.FaceDirectionsWorld = LudusWaveEdgeDiffractionZero1();
    value.FaceCount = 0u;
    return value;
}
LudusWaveEdgeDiffractionArray159 LudusWaveEdgeDiffractionZero3()
{
    LudusWaveEdgeDiffractionArray159 value;
    for (uint i = 0u; i < 2u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
LudusWaveEdgeDiffractionArray162 LudusWaveEdgeDiffractionZero4()
{
    LudusWaveEdgeDiffractionArray162 value;
    for (uint i = 0u; i < 3u; ++i)
    {
        value[i] = 0.0f;
    }
    return value;
}
LudusWaveEdgeDiffractionArray163 LudusWaveEdgeDiffractionZero5()
{
    LudusWaveEdgeDiffractionArray163 value;
    for (uint i = 0u; i < 3u; ++i)
    {
        value[i] = false;
    }
    return value;
}
WaveJonesMatrix LudusWaveEdgeDiffractionZero6()
{
    WaveJonesMatrix value;
    value.Isotropic = float2(0.0f);
    value.Linear = float2(0.0f);
    value.Diagonal = float2(0.0f);
    value.Rotation = float2(0.0f);
    return value;
}
WaveJonesAnisotropy LudusWaveEdgeDiffractionZero7()
{
    WaveJonesAnisotropy value;
    value.Linear = float2(0.0f);
    value.Diagonal = float2(0.0f);
    value.Rotation = float2(0.0f);
    return value;
}
#line 5 "wave_edge_diffraction.lusl"
static const uint WAVE_EDGE_DIFFRACTION_REFERENCE_STACK_SIZE = 64u;
static const uint WAVE_EDGE_DIFFRACTION_WAVE_REGION_TRIANGLES = 256u;
static const uint WAVE_EDGE_DIFFRACTION_WAVE_SAMPLING_TERMS = 8u;
static const uint WAVE_EDGE_DIFFRACTION_WAVE_UTD_CHAIN_CANDIDATES = 8u;
static const uint WAVE_EDGE_DIFFRACTION_EDGE_FACES = 2u;
#line 137 "wave_edge_diffraction.lusl"
struct WaveEdgeConnection
{
    float3 SourceWorld;
    float3 ReceiverWorld;
    float3 DirectionWorld;
#line 143 "wave_edge_diffraction.lusl"
    float3 AxisXWorld;
#line 146 "wave_edge_diffraction.lusl"
    float FrameHandedness;
    float DistanceWorld;
    float WavelengthWorld;
    float SigmaWorldSquared;
#line 152 "wave_edge_diffraction.lusl"
    float EnvelopeRadiusWorld;
    float EnvelopeSlope;
    float EndpointEscapeWorld;
    float RoundoffWorld;
    bool IsBallisticBlocked;
#line 159 "wave_edge_diffraction.lusl"
    float LegBeginWorld;
    float LegEndWorld;
#line 162 "wave_edge_diffraction.lusl"
    float WaistDepthWorld;
#line 165 "wave_edge_diffraction.lusl"
    bool IsDistantSource;
#line 167 "wave_edge_diffraction.lusl"
    WaveLegAstigmatism Astigmatism;
#line 169 "wave_edge_diffraction.lusl"
    float EnvelopeMinorToMajor;
    float3 EnvelopeAxisXWorld;
};
#line 175 "wave_edge_diffraction.lusl"
struct WaveJonesAnisotropy
{
    float2 Linear;
    float2 Diagonal;
    float2 Rotation;
};
#line 182 "wave_edge_diffraction.lusl"
WaveJonesMatrix MultiplyWaveJones(WaveJonesMatrix first, WaveJonesMatrix second)
{
    WaveJonesMatrix result;
    result.Isotropic = ((MultiplyWaveField(first.Isotropic, second.Isotropic) + MultiplyWaveField(first.Linear, second.Linear)) + MultiplyWaveField(first.Diagonal, second.Diagonal)) - MultiplyWaveField(first.Rotation, second.Rotation);
#line 188 "wave_edge_diffraction.lusl"
    result.Linear = ((MultiplyWaveField(first.Isotropic, second.Linear) + MultiplyWaveField(first.Linear, second.Isotropic)) - MultiplyWaveField(first.Diagonal, second.Rotation)) + MultiplyWaveField(first.Rotation, second.Diagonal);
#line 191 "wave_edge_diffraction.lusl"
    result.Diagonal = ((MultiplyWaveField(first.Isotropic, second.Diagonal) + MultiplyWaveField(first.Diagonal, second.Isotropic)) + MultiplyWaveField(first.Linear, second.Rotation)) - MultiplyWaveField(first.Rotation, second.Linear);
#line 194 "wave_edge_diffraction.lusl"
    result.Rotation = ((MultiplyWaveField(first.Isotropic, second.Rotation) + MultiplyWaveField(first.Rotation, second.Isotropic)) + MultiplyWaveField(first.Linear, second.Diagonal)) - MultiplyWaveField(first.Diagonal, second.Linear);
#line 197 "wave_edge_diffraction.lusl"
    return result;
}
#line 201 "wave_edge_diffraction.lusl"
float2 MeasureWaveEdgeOrientation(WaveEdgeConnection connection, float3 tangent)
{
    float3 axisYWorld = cross(connection.DirectionWorld, connection.AxisXWorld) * connection.FrameHandedness;
    float x = dot(tangent, connection.AxisXWorld);
    float y = dot(tangent, axisYWorld);
    float lengthSquared = (x * x) + (y * y);
    if ((lengthSquared <= 0.0f) || (IsFiniteBits(lengthSquared) == false))
    {
#line 208 "wave_edge_diffraction.lusl"
        return float2(0.0f);
    }
#line 209 "wave_edge_diffraction.lusl"
    return float2((x * x) - (y * y), (2.0f * x) * y) / lengthSquared;
}
#line 212 "wave_edge_diffraction.lusl"
float3 WhitenWaveEnvelopeRadial(WaveEdgeConnection connection, float3 radialWorld)
{
    if (connection.EnvelopeMinorToMajor == 1.0f)
    {
#line 215 "wave_edge_diffraction.lusl"
        return radialWorld;
    }
#line 216 "wave_edge_diffraction.lusl"
    float3 minorWorld = cross(connection.DirectionWorld, connection.EnvelopeAxisXWorld);
    return float3(dot(radialWorld, connection.EnvelopeAxisXWorld), dot(radialWorld, minorWorld) / connection.EnvelopeMinorToMajor, 0.0f);
}
#line 222 "wave_edge_diffraction.lusl"
bool IsInsideWaveEdgeEnvelope(WaveEdgeConnection connection, float3 radialWorld, float radiusWorld)
{
    float3 whitenedWorld = WhitenWaveEnvelopeRadial(connection, radialWorld);
    return (dot(whitenedWorld, whitenedWorld) > (radiusWorld * radiusWorld)) == false;
}
#line 230 "wave_edge_diffraction.lusl"
bool TryMeasureAstigmaticEdgeFoot(WaveEdgeConnection connection, float3 beginWorld, float3 endWorld, out float2 outFoot, out float2 outTangent, out float3 outTangentWorld)
{
#line 237 "wave_edge_diffraction.lusl"
    outFoot = float2(0.0f);
    outTangent = float2(0.0f);
    outTangentWorld = float3(0.0f);
    float3 axisYWorld = cross(connection.DirectionWorld, connection.AxisXWorld);
    float3 edgeWorld = endWorld - beginWorld;
    float edgeDepthWorld = dot(edgeWorld, connection.DirectionWorld);
    float3 transverseWorld = edgeWorld - (connection.DirectionWorld * edgeDepthWorld);
    float transverseLength = length(transverseWorld);
    if ((transverseLength <= 0.0f) || (IsFiniteBits(transverseLength) == false))
    {
#line 246 "wave_edge_diffraction.lusl"
        return false;
    }
#line 247 "wave_edge_diffraction.lusl"
    outTangent = float2(dot(transverseWorld, connection.AxisXWorld), dot(transverseWorld, axisYWorld)) / transverseLength;
#line 249 "wave_edge_diffraction.lusl"
    float3 offsetWorld = beginWorld - connection.SourceWorld;
    float2 beginPlaneWorld = float2(dot(offsetWorld, connection.AxisXWorld), dot(offsetWorld, axisYWorld));
    float alongWorld = -dot(beginPlaneWorld, outTangent);
    outFoot = float2(dot(offsetWorld, connection.DirectionWorld) + ((edgeDepthWorld * alongWorld) / transverseLength), (beginPlaneWorld.y * outTangent.x) - (beginPlaneWorld.x * outTangent.y));
#line 254 "wave_edge_diffraction.lusl"
    outTangentWorld = transverseWorld / transverseLength;
    return true;
}
bool IsWaveSymmetricPositive(float3 value)
{
    return (value.x > 0.0f) && (ComputeWaveSymmetricDeterminant(value) > 0.0f);
}
#line 262 "wave_edge_diffraction.lusl"
float2 FitAstigmaticWaveSide(float3 depth, float2 foot, float2 tangent)
{
    float2 normal = float2(-tangent.y, tangent.x);
    float3 inverse = InvertWaveSymmetric(depth);
    return float2(EvaluateWaveBilinear(depth, normal, normal), ((-foot.y) * EvaluateWaveBilinear(inverse, tangent, normal)) / EvaluateWaveBilinear(inverse, tangent, tangent));
}
#line 274 "wave_edge_diffraction.lusl"
WaveEdgeConnection MakeAstigmaticWaveEdgeConnection(WaveEdgeConnection connection, float3 firstBeginWorld, float3 firstEndWorld, float3 lastBeginWorld, float3 lastEndWorld, bool isSingleEdge)
{
#line 281 "wave_edge_diffraction.lusl"
    if (connection.Astigmatism.IsAstigmatic == false)
    {
#line 282 "wave_edge_diffraction.lusl"
        return connection;
    }
#line 283 "wave_edge_diffraction.lusl"
    float2 firstFoot;
    float2 firstTangent;
    float3 firstTangentWorld;
    float2 lastFoot;
    float2 lastTangent;
    float3 lastTangentWorld;
    if ((TryMeasureAstigmaticEdgeFoot(connection, firstBeginWorld, firstEndWorld, firstFoot, firstTangent, firstTangentWorld) == false) || (TryMeasureAstigmaticEdgeFoot(connection, lastBeginWorld, lastEndWorld, lastFoot, lastTangent, lastTangentWorld) == false))
    {
#line 301 "wave_edge_diffraction.lusl"
        return connection;
    }
#line 302 "wave_edge_diffraction.lusl"
    float3 firstSource = connection.Astigmatism.SourceWorld + float3(firstFoot.x, 0.0f, firstFoot.x);
    float lastRemainingWorld = connection.DistanceWorld - lastFoot.x;
    float3 lastReceiver = connection.Astigmatism.ReceiverWorld + float3(lastRemainingWorld, 0.0f, lastRemainingWorld);
    if (((connection.IsDistantSource == false) && (IsWaveSymmetricPositive(firstSource) == false)) || (IsWaveSymmetricPositive(lastReceiver) == false))
    {
        return connection;
    }
#line 308 "wave_edge_diffraction.lusl"
    float2 sourceSide = FitAstigmaticWaveSide(firstSource, firstFoot, firstTangent);
    float2 receiverSide = FitAstigmaticWaveSide(lastReceiver, lastFoot, lastTangent);
    if (isSingleEdge == true)
    {
        float3 combined = InvertWaveSymmetric(lastReceiver);
        if (connection.IsDistantSource == false)
        {
#line 314 "wave_edge_diffraction.lusl"
            combined += InvertWaveSymmetric(firstSource);
        }
#line 315 "wave_edge_diffraction.lusl"
        float2 normal = float2(-firstTangent.y, firstTangent.x);
        float parameterWorld = EvaluateWaveBilinear(InvertWaveSymmetric(combined), normal, normal);
        float shiftWorld = ((-firstFoot.y) * EvaluateWaveBilinear(combined, firstTangent, normal)) / EvaluateWaveBilinear(combined, firstTangent, firstTangent);
#line 319 "wave_edge_diffraction.lusl"
        sourceSide.y = shiftWorld;
        receiverSide.y = shiftWorld;
        if (connection.IsDistantSource == true)
        {
#line 322 "wave_edge_diffraction.lusl"
            receiverSide.x = parameterWorld;
        }
        else
        {
#line 325 "wave_edge_diffraction.lusl"
            float inverseReceiver = (1.0f / parameterWorld) - (1.0f / sourceSide.x);
            if ((inverseReceiver <= 0.0f) || (IsFiniteBits(inverseReceiver) == false))
            {
#line 327 "wave_edge_diffraction.lusl"
                return connection;
            }
#line 328 "wave_edge_diffraction.lusl"
            receiverSide.x = 1.0f / inverseReceiver;
        }
    }
    if (((((IsFiniteBits(sourceSide.x) == false) || (IsFiniteBits(sourceSide.y) == false)) || (IsFiniteBits(receiverSide.x) == false)) || (IsFiniteBits(receiverSide.y) == false)) || (receiverSide.x <= 0.0f))
    {
        return connection;
    }
#line 334 "wave_edge_diffraction.lusl"
    WaveEdgeConnection result = connection;
    float sourceDepthWorld = (connection.IsDistantSource == true) ? 0.0f : (firstFoot.x - sourceSide.x);
    if (connection.IsDistantSource == false)
    {
#line 337 "wave_edge_diffraction.lusl"
        result.SourceWorld = (connection.SourceWorld + (connection.DirectionWorld * sourceDepthWorld)) + (firstTangentWorld * sourceSide.y);
    }
    float receiverDepthWorld = lastFoot.x + receiverSide.x;
    result.ReceiverWorld = (connection.SourceWorld + (connection.DirectionWorld * receiverDepthWorld)) + (lastTangentWorld * receiverSide.y);
#line 342 "wave_edge_diffraction.lusl"
    result.DistanceWorld = receiverDepthWorld - sourceDepthWorld;
    result.LegBeginWorld = connection.LegBeginWorld - sourceDepthWorld;
    result.LegEndWorld = connection.LegEndWorld - sourceDepthWorld;
    return result;
}
#line 348 "wave_edge_diffraction.lusl"
float3 GetWaveIncidentOriginWorld(WaveEdgeConnection connection, float3 pointWorld)
{
    if (connection.IsDistantSource == false)
    {
#line 351 "wave_edge_diffraction.lusl"
        return connection.SourceWorld;
    }
#line 352 "wave_edge_diffraction.lusl"
    return pointWorld - (connection.DirectionWorld * dot(pointWorld - connection.SourceWorld, connection.DirectionWorld));
}
#line 356 "wave_edge_diffraction.lusl"
[noinline]
WaveQuery IsWaveSegmentClear(SceneContext scene, float3 beginWorld, float3 endWorld, float nearWorld, float farMarginWorld, uint2 excluded, out bool outIsClear)
{
#line 364 "wave_edge_diffraction.lusl"
    outIsClear = true;
    float3 deltaWorld = endWorld - beginWorld;
    float lengthWorld = length(deltaWorld);
    if ((lengthWorld - farMarginWorld) <= nearWorld)
    {
#line 368 "wave_edge_diffraction.lusl"
        return WaveQuery::Ready;
    }
#line 369 "wave_edge_diffraction.lusl"
    EllipticalCone ray = LudusWaveEdgeDiffractionZero0();
    ray.OriginWorld = beginWorld;
    ray.DirectionWorld = deltaWorld / lengthWorld;
    float3 helperWorld = (abs(ray.DirectionWorld.y) < WAVE_CONNECTION_FRAME_HELPER_COSINE) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
#line 374 "wave_edge_diffraction.lusl"
    ray.AxisXWorld = normalize(cross(helperWorld, ray.DirectionWorld));
    ray.MinorToMajor = 1.0f;
    ray.NearWorld = nearWorld;
    ray.FarWorld = lengthWorld - farMarginWorld;
    bool isBlocked;
    WaveQuery status = TraceWaveBallistic(scene, ray, excluded, isBlocked);
    outIsClear = isBlocked == false;
    return status;
}
#line 384 "wave_edge_diffraction.lusl"
uint FindUtdCorner(TriangleData triangle, float3 position)
{
    if (all(asuint(triangle.Position0World) == asuint(position)) == true)
    {
#line 387 "wave_edge_diffraction.lusl"
        return 0u;
    }
#line 388 "wave_edge_diffraction.lusl"
    if (all(asuint(triangle.Position1World) == asuint(position)) == true)
    {
#line 389 "wave_edge_diffraction.lusl"
        return 1u;
    }
#line 390 "wave_edge_diffraction.lusl"
    if (all(asuint(triangle.Position2World) == asuint(position)) == true)
    {
#line 391 "wave_edge_diffraction.lusl"
        return 2u;
    }
#line 392 "wave_edge_diffraction.lusl"
    return WAVE_UTD_NO_CORNER;
}
float3 GetUtdCorner(TriangleData triangle, uint corner)
{
    return (corner == 0u) ? triangle.Position0World : ((corner == 1u) ? triangle.Position1World : triangle.Position2World);
}
#line 401 "wave_edge_diffraction.lusl"
bool IsUtdEdgeInsideBounds(float3 minimumWorld, float3 maximumWorld, float3 beginWorld, float3 endWorld)
{
    return (((any(beginWorld < minimumWorld) == false) && (any(beginWorld > maximumWorld) == false)) && (any(endWorld < minimumWorld) == false)) && (any(endWorld > maximumWorld) == false);
}
#line 408 "wave_edge_diffraction.lusl"
[noinline]
WaveQuery FindWaveEdgeFacesOutsideRegion(SceneContext scene, WaveInteractionRegion region, float3 beginWorld, float3 endWorld, out uint outTriangle, out uint outBeginCorner, out uint outEndCorner, out uint outCount)
{
#line 417 "wave_edge_diffraction.lusl"
    outTriangle = WAVE_UTD_NO_TRIANGLE;
    outBeginCorner = 0u;
    outEndCorner = 0u;
    outCount = 0u;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    uint stack[64];
    uint stackCount = (nodeCount == 0u) ? 0u : 1u;
    stack[0u] = 0u;
    while ((stackCount > 0u) && (outCount < WAVE_EDGE_DIFFRACTION_EDGE_FACES))
    {
        stackCount--;
        uint nodeIndex = stack[stackCount];
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if ((nodeIndex >= nodeCount) || (node.IsValid == false))
        {
#line 431 "wave_edge_diffraction.lusl"
            return WaveQuery::Invalid;
        }
#line 432 "wave_edge_diffraction.lusl"
        if (IsUtdEdgeInsideBounds(node.MinimumWorld, node.MaximumWorld, beginWorld, endWorld) == false)
        {
#line 433 "wave_edge_diffraction.lusl"
            continue;
        }
#line 434 "wave_edge_diffraction.lusl"
        if (node.TriangleCount == 0u)
        {
            if (stackCount > 62u)
            {
#line 437 "wave_edge_diffraction.lusl"
                return WaveQuery::Invalid;
            }
#line 438 "wave_edge_diffraction.lusl"
            stack[stackCount] = node.Right;
            stackCount++;
            stack[stackCount] = node.Left;
            stackCount++;
            continue;
        }
        for (uint slot = 0u; (slot < node.TriangleCount) && (outCount < WAVE_EDGE_DIFFRACTION_EDGE_FACES); slot++)
        {
            uint triangleIndex = GetGeometryHierarchyTriangle(scene, node.FirstTriangle + slot);
            TriangleData candidate = GetTriangle(scene, triangleIndex);
            if (candidate.IsValid == false)
            {
#line 449 "wave_edge_diffraction.lusl"
                return WaveQuery::Invalid;
            }
#line 450 "wave_edge_diffraction.lusl"
            bool isInRegion = false;
            for (uint member = 0u; member < region.TriangleCount; member++)
            {
                if (region.Triangles[member] == triangleIndex)
                {
                    isInRegion = true;
                    break;
                }
            }
            if (isInRegion == true)
            {
#line 460 "wave_edge_diffraction.lusl"
                continue;
            }
#line 461 "wave_edge_diffraction.lusl"
            uint candidateBegin = FindUtdCorner(candidate, beginWorld);
            uint candidateEnd = FindUtdCorner(candidate, endWorld);
            if ((candidateBegin == WAVE_UTD_NO_CORNER) || (candidateEnd == WAVE_UTD_NO_CORNER))
            {
#line 464 "wave_edge_diffraction.lusl"
                continue;
            }
#line 465 "wave_edge_diffraction.lusl"
            if (outCount == 0u)
            {
                outTriangle = triangleIndex;
                outBeginCorner = candidateBegin;
                outEndCorner = candidateEnd;
            }
            outCount++;
        }
    }
    return WaveQuery::Ready;
}
static const uint WAVE_UTD_MAX_CHAIN_EDGES = 3u;
#line 478 "wave_edge_diffraction.lusl"
static const uint WAVE_UTD_CORNER_BITS = 2u;
static const uint WAVE_UTD_CORNER_MASK = 3u;
static const uint WAVE_UTD_FACE_COUNT_SHIFT = 8u;
static const uint WAVE_UTD_REGION_SHIFT = 16u;
#line 485 "wave_edge_diffraction.lusl"
struct UtdChainCandidates
{
    uint2 Triangles[8];
    uint Corners[8];
    uint Count;
    uint CurrentRegion;
    uint RegionCount;
    uint LastRegion;
};
uint GetUtdChainCorner(uint corners, uint face, uint end)
{
    return (corners >> ((((2u * face) + end) * WAVE_UTD_CORNER_BITS) & 31u)) & WAVE_UTD_CORNER_MASK;
}
#line 500 "wave_edge_diffraction.lusl"
bool TryMakeUtdChainEdge(SceneContext scene, UtdChainCandidates candidates, uint entry, out UtdEdge outEdge)
{
    outEdge = LudusWaveEdgeDiffractionZero2();
    uint corners = candidates.Corners[entry];
    TriangleData first = GetTriangle(scene, candidates.Triangles[entry].x);
    outEdge.BeginWorld = GetUtdCorner(first, GetUtdChainCorner(corners, 0u, 0u));
    outEdge.EndWorld = GetUtdCorner(first, GetUtdChainCorner(corners, 0u, 1u));
    outEdge.FaceCount = (corners >> WAVE_UTD_FACE_COUNT_SHIFT) & WAVE_UTD_CORNER_MASK;
    float3 tangent = normalize(outEdge.EndWorld - outEdge.BeginWorld);
    for (uint face = 0u; face < outEdge.FaceCount; face++)
    {
        TriangleData owner = GetTriangle(scene, (face == 0u) ? candidates.Triangles[entry].x : candidates.Triangles[entry].y);
#line 513 "wave_edge_diffraction.lusl"
        uint third = (WAVE_UTD_CORNER_INDEX_SUM - GetUtdChainCorner(corners, face, 0u)) - GetUtdChainCorner(corners, face, 1u);
#line 515 "wave_edge_diffraction.lusl"
        float3 offsetWorld = GetUtdCorner(owner, third) - outEdge.BeginWorld;
        float3 inFaceWorld = offsetWorld - (tangent * dot(offsetWorld, tangent));
        float inFaceLength = length(inFaceWorld);
        if ((inFaceLength <= 0.0f) || (IsFiniteBits(inFaceLength) == false))
        {
#line 519 "wave_edge_diffraction.lusl"
            return false;
        }
#line 520 "wave_edge_diffraction.lusl"
        outEdge.FaceDirectionsWorld[face] = inFaceWorld / inFaceLength;
    }
    return true;
}
#line 527 "wave_edge_diffraction.lusl"
WaveQuery AddUtdChainCandidate(SceneContext scene, WaveEdgeConnection connection, WaveInteractionRegion region, UtdEdge edge, uint2 faceTriangles, uint corners, inout UtdChainCandidates inoutCandidates)
{
#line 535 "wave_edge_diffraction.lusl"
    if ((edge.FaceCount == WAVE_EDGE_DIFFRACTION_EDGE_FACES) && (dot(edge.FaceDirectionsWorld[0u], edge.FaceDirectionsWorld[1u]) < (0.000001f - 1.0f)))
    {
        return WaveQuery::Ready;
    }
#line 538 "wave_edge_diffraction.lusl"
    float3 beginOffsetWorld = edge.BeginWorld - connection.SourceWorld;
    float3 endOffsetWorld = edge.EndWorld - connection.SourceWorld;
    float beginDepthWorld = dot(beginOffsetWorld, connection.DirectionWorld);
    float endDepthWorld = dot(endOffsetWorld, connection.DirectionWorld);
    float lowerParameter = 0.0f;
    float upperParameter = 1.0f;
    float depthChangeWorld = endDepthWorld - beginDepthWorld;
    if (depthChangeWorld == 0.0f)
    {
        if ((beginDepthWorld < region.Frustum.NearWorld) || (beginDepthWorld > region.Frustum.FarWorld))
        {
#line 548 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
    }
    else
    {
#line 552 "wave_edge_diffraction.lusl"
        float nearParameter = (region.Frustum.NearWorld - beginDepthWorld) / depthChangeWorld;
        float farParameter = (region.Frustum.FarWorld - beginDepthWorld) / depthChangeWorld;
        lowerParameter = max(lowerParameter, min(nearParameter, farParameter));
        upperParameter = min(upperParameter, max(nearParameter, farParameter));
        if (lowerParameter > upperParameter)
        {
#line 557 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
    }
    float3 beginRadialWorld = WhitenWaveEnvelopeRadial(connection, beginOffsetWorld - (connection.DirectionWorld * beginDepthWorld));
#line 562 "wave_edge_diffraction.lusl"
    float3 radialChangeWorld = WhitenWaveEnvelopeRadial(connection, endOffsetWorld - (connection.DirectionWorld * endDepthWorld)) - beginRadialWorld;
#line 565 "wave_edge_diffraction.lusl"
    float radialChangeSquared = dot(radialChangeWorld, radialChangeWorld);
    float closestParameter = (radialChangeSquared > 0.0f) ? min(upperParameter, max(lowerParameter, (-dot(beginRadialWorld, radialChangeWorld)) / radialChangeSquared)) : lowerParameter;
#line 570 "wave_edge_diffraction.lusl"
    float3 closestRadialWorld = beginRadialWorld + (radialChangeWorld * closestParameter);
    float deepestWorld = max(beginDepthWorld + (depthChangeWorld * lowerParameter), beginDepthWorld + (depthChangeWorld * upperParameter));
#line 573 "wave_edge_diffraction.lusl"
    float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + (connection.EnvelopeSlope * deepestWorld);
    if (dot(closestRadialWorld, closestRadialWorld) > (envelopeRadiusWorld * envelopeRadiusWorld))
    {
#line 575 "wave_edge_diffraction.lusl"
        return WaveQuery::Ready;
    }
    for (uint entry = 0u; entry < inoutCandidates.Count; entry++)
    {
        uint entryCorners = inoutCandidates.Corners[entry];
        TriangleData owner = GetTriangle(scene, inoutCandidates.Triangles[entry].x);
        float3 entryBegin = GetUtdCorner(owner, GetUtdChainCorner(entryCorners, 0u, 0u));
        float3 entryEnd = GetUtdCorner(owner, GetUtdChainCorner(entryCorners, 0u, 1u));
        bool isSame = (all(asuint(entryBegin) == asuint(edge.BeginWorld)) == true) && (all(asuint(entryEnd) == asuint(edge.EndWorld)) == true);
#line 585 "wave_edge_diffraction.lusl"
        bool isReversed = (all(asuint(entryBegin) == asuint(edge.EndWorld)) == true) && (all(asuint(entryEnd) == asuint(edge.BeginWorld)) == true);
#line 587 "wave_edge_diffraction.lusl"
        if ((isSame == true) || (isReversed == true))
        {
#line 588 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
    }
#line 590 "wave_edge_diffraction.lusl"
    if ((inoutCandidates.Count == 0u) || (inoutCandidates.LastRegion != inoutCandidates.CurrentRegion))
    {
        inoutCandidates.RegionCount++;
        inoutCandidates.LastRegion = inoutCandidates.CurrentRegion;
    }
    if ((inoutCandidates.Count == 8u) || (inoutCandidates.RegionCount > 3u))
    {
        return WaveQuery::Capacity;
    }
#line 598 "wave_edge_diffraction.lusl"
    inoutCandidates.Triangles[inoutCandidates.Count] = faceTriangles;
    inoutCandidates.Corners[inoutCandidates.Count] = (corners | (edge.FaceCount << WAVE_UTD_FACE_COUNT_SHIFT)) | (inoutCandidates.CurrentRegion << WAVE_UTD_REGION_SHIFT);
#line 601 "wave_edge_diffraction.lusl"
    inoutCandidates.Count++;
    return WaveQuery::Ready;
}
#line 607 "wave_edge_diffraction.lusl"
WaveQuery AddUtdRegionEdgeFields(SceneContext scene, WaveEdgeConnection connection, WaveInteractionRegion region, bool isCollecting, inout UtdChainCandidates inoutCandidates, bool isRecordingTerms, inout WaveSamplingTerms inoutTerms, inout float2 inoutField, bool isConducting, inout WaveJonesAnisotropy inoutAnisotropy)
{
#line 618 "wave_edge_diffraction.lusl"
    for (uint slot = 0u; slot < region.TriangleCount; slot++)
    {
        TriangleData triangle = GetTriangle(scene, region.Triangles[slot]);
        for (uint corner = 0u; corner < WAVE_UTD_TRIANGLE_CORNERS; corner++)
        {
            uint endCorner = (corner + 1u) % WAVE_UTD_TRIANGLE_CORNERS;
            float3 beginWorld = GetUtdCorner(triangle, corner);
            float3 endWorld = GetUtdCorner(triangle, endCorner);
            if (all(asuint(beginWorld) == asuint(endWorld)) == true)
            {
#line 627 "wave_edge_diffraction.lusl"
                continue;
            }
#line 628 "wave_edge_diffraction.lusl"
            uint faceTriangles[2] = LudusWaveEdgeDiffractionZero3();
            faceTriangles[0u] = region.Triangles[slot];
            faceTriangles[1u] = WAVE_UTD_NO_TRIANGLE;
            uint faceBegins[2] = LudusWaveEdgeDiffractionZero3();
            faceBegins[0u] = corner;
            uint faceEnds[2] = LudusWaveEdgeDiffractionZero3();
            faceEnds[0u] = endCorner;
            uint faceCount = 1u;
            bool isVisitedElsewhere = false;
            for (uint other = 0u; other < region.TriangleCount; other++)
            {
                if (other == slot)
                {
#line 640 "wave_edge_diffraction.lusl"
                    continue;
                }
#line 641 "wave_edge_diffraction.lusl"
                TriangleData candidate = GetTriangle(scene, region.Triangles[other]);
                uint candidateBegin = FindUtdCorner(candidate, beginWorld);
                uint candidateEnd = FindUtdCorner(candidate, endWorld);
                if ((candidateBegin == WAVE_UTD_NO_CORNER) || (candidateEnd == WAVE_UTD_NO_CORNER))
                {
#line 645 "wave_edge_diffraction.lusl"
                    continue;
                }
#line 646 "wave_edge_diffraction.lusl"
                if ((other < slot) || (faceCount == WAVE_EDGE_DIFFRACTION_EDGE_FACES))
                {
                    isVisitedElsewhere = true;
                    break;
                }
                faceTriangles[faceCount] = region.Triangles[other];
                faceBegins[faceCount] = candidateBegin;
                faceEnds[faceCount] = candidateEnd;
                faceCount++;
            }
            if (isVisitedElsewhere == true)
            {
#line 657 "wave_edge_diffraction.lusl"
                continue;
            }
#line 658 "wave_edge_diffraction.lusl"
            float3 edgeWorld = endWorld - beginWorld;
            float lengthWorld = length(edgeWorld);
            float3 tangent = edgeWorld / lengthWorld;
            UtdEdge edge = LudusWaveEdgeDiffractionZero2();
            edge.BeginWorld = beginWorld;
            edge.EndWorld = endWorld;
            bool isDegenerate = false;
            for (uint face = 0u; face < faceCount; face++)
            {
                TriangleData owner = GetTriangle(scene, faceTriangles[face]);
                uint third = (WAVE_UTD_CORNER_INDEX_SUM - faceBegins[face]) - faceEnds[face];
                float3 offsetWorld = GetUtdCorner(owner, third) - beginWorld;
                float3 inFaceWorld = offsetWorld - (tangent * dot(offsetWorld, tangent));
                float inFaceLength = length(inFaceWorld);
                if ((inFaceLength <= 0.0f) || (IsFiniteBits(inFaceLength) == false))
                {
                    isDegenerate = true;
                    break;
                }
                edge.FaceDirectionsWorld[face] = inFaceWorld / inFaceLength;
            }
            if (isDegenerate == true)
            {
#line 680 "wave_edge_diffraction.lusl"
                continue;
            }
#line 681 "wave_edge_diffraction.lusl"
            edge.FaceCount = faceCount;
            if (isCollecting == true)
            {
                uint corners = ((faceBegins[0u] | (faceEnds[0u] << WAVE_UTD_CORNER_BITS)) | (faceBegins[1u] << 4u)) | (faceEnds[1u] << 6u);
#line 687 "wave_edge_diffraction.lusl"
                WaveQuery candidateStatus = AddUtdChainCandidate(scene, connection, region, edge, uint2(faceTriangles[0u], faceTriangles[1u]), corners, inoutCandidates);
#line 694 "wave_edge_diffraction.lusl"
                if (candidateStatus != WaveQuery::Ready)
                {
#line 695 "wave_edge_diffraction.lusl"
                    return candidateStatus;
                }
            }
            WaveEdgeConnection rays = MakeAstigmaticWaveEdgeConnection(connection, beginWorld, endWorld, beginWorld, endWorld, true);
#line 700 "wave_edge_diffraction.lusl"
            UtdEdgeField diffracted = EvaluateUtdIncidentEdgeField(edge, rays.SourceWorld, rays.DirectionWorld, rays.IsDistantSource, rays.ReceiverWorld, rays.WavelengthWorld);
#line 706 "wave_edge_diffraction.lusl"
            if (diffracted.IsDiffracting == false)
            {
#line 707 "wave_edge_diffraction.lusl"
                continue;
            }
#line 708 "wave_edge_diffraction.lusl"
            float3 pointOffsetWorld = diffracted.PointWorld - connection.SourceWorld;
            float axialWorld = dot(pointOffsetWorld, connection.DirectionWorld);
            float3 radialWorld = pointOffsetWorld - (connection.DirectionWorld * axialWorld);
            float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + (connection.EnvelopeSlope * axialWorld);
            if (((axialWorld < region.Frustum.NearWorld) || (axialWorld > region.Frustum.FarWorld)) || (IsInsideWaveEdgeEnvelope(connection, radialWorld, envelopeRadiusWorld) == false))
            {
                continue;
            }
#line 715 "wave_edge_diffraction.lusl"
            float edgeCoordinate = dot(diffracted.PointWorld - beginWorld, tangent) / lengthWorld;
            UtdEdge covered = edge;
            covered.FaceCount = 0u;
#line 719 "wave_edge_diffraction.lusl"
            bool isEdgeConducting = isConducting;
            for (uint face = 0u; face < faceCount; face++)
            {
                float3 weights = float3(0.0f);
                weights[faceBegins[face]] = 1.0f - edgeCoordinate;
                weights[faceEnds[face]] = edgeCoordinate;
                if (IsWaveTriangleCovered(scene, faceTriangles[face], weights.yz) == true)
                {
                    covered.FaceDirectionsWorld[covered.FaceCount] = edge.FaceDirectionsWorld[face];
                    covered.FaceCount++;
                    isEdgeConducting = (isEdgeConducting == true) && (IsWaveTriangleConducting(scene, faceTriangles[face]) == true);
                }
            }
#line 733 "wave_edge_diffraction.lusl"
            if (covered.FaceCount == 0u)
            {
#line 734 "wave_edge_diffraction.lusl"
                continue;
            }
#line 735 "wave_edge_diffraction.lusl"
            if ((covered.FaceCount != edge.FaceCount) || (isEdgeConducting == true))
            {
                diffracted = EvaluateUtdIncidentEdgeBoundaryField(covered, rays.SourceWorld, rays.DirectionWorld, rays.IsDistantSource, rays.ReceiverWorld, rays.WavelengthWorld, isEdgeConducting);
#line 744 "wave_edge_diffraction.lusl"
                if (diffracted.IsDiffracting == false)
                {
#line 745 "wave_edge_diffraction.lusl"
                    continue;
                }
            }
#line 747 "wave_edge_diffraction.lusl"
            uint2 excluded = uint2(faceTriangles[0u], faceTriangles[1u]);
#line 750 "wave_edge_diffraction.lusl"
            float3 incidentOriginWorld = GetWaveIncidentOriginWorld(rays, diffracted.PointWorld);
            float3 incidentWorld = diffracted.PointWorld - incidentOriginWorld;
            float3 diffractedWorld = rays.ReceiverWorld - diffracted.PointWorld;
            float incidentAxialWorld = dot(incidentWorld, rays.DirectionWorld);
            float diffractedAxialWorld = dot(diffractedWorld, rays.DirectionWorld);
            float beyondLegWorld = rays.DistanceWorld - rays.LegEndWorld;
            if (((rays.LegBeginWorld > 0.0f) && (incidentAxialWorld <= 0.0f)) || ((beyondLegWorld > 0.0f) && (diffractedAxialWorld <= 0.0f)))
            {
                continue;
            }
#line 759 "wave_edge_diffraction.lusl"
            float incidentNearWorld = (rays.LegBeginWorld > 0.0f) ? (rays.EndpointEscapeWorld + ((rays.LegBeginWorld * length(incidentWorld)) / incidentAxialWorld)) : rays.EndpointEscapeWorld;
#line 763 "wave_edge_diffraction.lusl"
            float diffractedMarginWorld = (beyondLegWorld > 0.0f) ? (rays.EndpointEscapeWorld + ((beyondLegWorld * length(diffractedWorld)) / diffractedAxialWorld)) : rays.EndpointEscapeWorld;
#line 767 "wave_edge_diffraction.lusl"
            bool isIncidentClear;
            WaveQuery status = IsWaveSegmentClear(scene, incidentOriginWorld, diffracted.PointWorld, incidentNearWorld, 0.0f, excluded, isIncidentClear);
#line 775 "wave_edge_diffraction.lusl"
            if (status != WaveQuery::Ready)
            {
#line 776 "wave_edge_diffraction.lusl"
                return status;
            }
#line 777 "wave_edge_diffraction.lusl"
            if (isIncidentClear == false)
            {
#line 778 "wave_edge_diffraction.lusl"
                continue;
            }
#line 779 "wave_edge_diffraction.lusl"
            bool isDiffractedClear;
            status = IsWaveSegmentClear(scene, diffracted.PointWorld, rays.ReceiverWorld, 0.0f, diffractedMarginWorld, excluded, isDiffractedClear);
#line 787 "wave_edge_diffraction.lusl"
            if (status != WaveQuery::Ready)
            {
#line 788 "wave_edge_diffraction.lusl"
                return status;
            }
#line 789 "wave_edge_diffraction.lusl"
            if (isDiffractedClear == true)
            {
                inoutField += diffracted.Field;
                if (isEdgeConducting == true)
                {
#line 795 "wave_edge_diffraction.lusl"
                    float2 orientation = MeasureWaveEdgeOrientation(connection, tangent);
                    inoutAnisotropy.Linear -= diffracted.ReflectionField * orientation.x;
                    inoutAnisotropy.Diagonal -= diffracted.ReflectionField * orientation.y;
                }
                if (isRecordingTerms == true)
                {
#line 800 "wave_edge_diffraction.lusl"
                    AddWaveSamplingTerm(inoutTerms, diffracted.Field, diffracted.PointWorld);
                }
            }
        }
    }
#line 804 "wave_edge_diffraction.lusl"
    return WaveQuery::Ready;
}
#line 810 "wave_edge_diffraction.lusl"
WaveQuery AddUtdChainSequenceField(SceneContext scene, WaveEdgeConnection connection, UtdChainCandidates candidates, uint3 chosen, uint count, inout float2 inoutField, bool isConducting, inout WaveJonesAnisotropy inoutAnisotropy)
{
#line 819 "wave_edge_diffraction.lusl"
    UtdEdge edges[3];
    float3 tangents[3];
    float lengths[3];
    float along[3];
    for (uint index = 0u; index < count; index++)
    {
        if (TryMakeUtdChainEdge(scene, candidates, chosen[index], edges[index]) == false)
        {
#line 826 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
    }
    WaveEdgeConnection rays = MakeAstigmaticWaveEdgeConnection(connection, edges[0u].BeginWorld, edges[0u].EndWorld, edges[count - 1u].BeginWorld, edges[count - 1u].EndWorld, false);
#line 835 "wave_edge_diffraction.lusl"
    float3 sourceWorld = rays.SourceWorld;
    float3 receiverWorld = rays.ReceiverWorld;
    bool isPlaneWave = connection.IsDistantSource;
    float3 axisWorld = (isPlaneWave == true) ? connection.DirectionWorld : normalize(receiverWorld - sourceWorld);
    for (uint index = 0u; index < count; index++)
    {
        float3 edgeWorld = edges[index].EndWorld - edges[index].BeginWorld;
        lengths[index] = length(edgeWorld);
        tangents[index] = edgeWorld / lengths[index];
#line 845 "wave_edge_diffraction.lusl"
        float3 offsetWorld = edges[index].BeginWorld - receiverWorld;
        float cosine = dot(tangents[index], axisWorld);
        float tangentOffset = dot(tangents[index], offsetWorld);
        float axisOffset = dot(axisWorld, offsetWorld);
        float sineSquared = 1.0f - (cosine * cosine);
        along[index] = (sineSquared > 0.0f) ? (((cosine * axisOffset) - tangentOffset) / sineSquared) : (-tangentOffset);
    }
#line 854 "wave_edge_diffraction.lusl"
    float stepToleranceWorld = max(0.0625f * connection.WavelengthWorld, connection.RoundoffWorld);
#line 856 "wave_edge_diffraction.lusl"
    bool isConverged = false;
    for (uint step = 0u; (step < 16u) && (isConverged == false); step++)
    {
        float gradient[3] = LudusWaveEdgeDiffractionZero4();
        float diagonal[3] = LudusWaveEdgeDiffractionZero4();
        float off[3] = LudusWaveEdgeDiffractionZero4();
        if (isPlaneWave == true)
        {
#line 863 "wave_edge_diffraction.lusl"
            gradient[0u] += dot(connection.DirectionWorld, tangents[0u]);
        }
#line 864 "wave_edge_diffraction.lusl"
        for (uint segment = (isPlaneWave == true) ? 1u : 0u; segment <= count; segment++)
        {
            bool hasBegin = segment > 0u;
            bool hasEnd = segment < count;
            float3 beginWorld = (hasBegin == true) ? (edges[segment - 1u].BeginWorld + (tangents[segment - 1u] * along[segment - 1u])) : sourceWorld;
#line 871 "wave_edge_diffraction.lusl"
            float3 endWorld = (hasEnd == true) ? (edges[segment].BeginWorld + (tangents[segment] * along[segment])) : receiverWorld;
#line 873 "wave_edge_diffraction.lusl"
            float3 deltaWorld = endWorld - beginWorld;
            float lengthWorld = length(deltaWorld);
            if ((lengthWorld <= 0.0f) || (IsFiniteBits(lengthWorld) == false))
            {
#line 876 "wave_edge_diffraction.lusl"
                return WaveQuery::Ready;
            }
#line 877 "wave_edge_diffraction.lusl"
            float3 direction = deltaWorld / lengthWorld;
            float beginCosine = 0.0f;
            float endCosine = 0.0f;
            if (hasBegin == true)
            {
                beginCosine = dot(direction, tangents[segment - 1u]);
                gradient[segment - 1u] -= beginCosine;
                diagonal[segment - 1u] += (1.0f - (beginCosine * beginCosine)) / lengthWorld;
            }
            if (hasEnd == true)
            {
                endCosine = dot(direction, tangents[segment]);
                gradient[segment] += endCosine;
                diagonal[segment] += (1.0f - (endCosine * endCosine)) / lengthWorld;
            }
            if ((hasBegin == true) && (hasEnd == true))
            {
#line 893 "wave_edge_diffraction.lusl"
                off[segment - 1u] -= (dot(tangents[segment - 1u], tangents[segment]) - (beginCosine * endCosine)) / lengthWorld;
            }
        }
#line 897 "wave_edge_diffraction.lusl"
        float ratio[3] = LudusWaveEdgeDiffractionZero4();
        float pivot = diagonal[0u];
        if ((pivot <= 0.0f) || (IsFiniteBits(pivot) == false))
        {
#line 900 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 901 "wave_edge_diffraction.lusl"
        ratio[0u] = off[0u] / pivot;
        gradient[0u] = (-gradient[0u]) / pivot;
        for (uint index = 1u; index < count; index++)
        {
            pivot = diagonal[index] - (off[index - 1u] * ratio[index - 1u]);
            if ((pivot <= 0.0f) || (IsFiniteBits(pivot) == false))
            {
#line 907 "wave_edge_diffraction.lusl"
                return WaveQuery::Ready;
            }
#line 908 "wave_edge_diffraction.lusl"
            ratio[index] = off[index] / pivot;
            gradient[index] = ((-gradient[index]) - (off[index - 1u] * gradient[index - 1u])) / pivot;
        }
        for (uint index = count - 1u; index > 0u; index--)
        {
#line 912 "wave_edge_diffraction.lusl"
            gradient[index - 1u] -= ratio[index - 1u] * gradient[index];
        }
#line 913 "wave_edge_diffraction.lusl"
        float largestStepWorld = 0.0f;
        for (uint index = 0u; index < count; index++)
        {
#line 917 "wave_edge_diffraction.lusl"
            float stepWorld = clamp(gradient[index], -lengths[index], lengths[index]);
            along[index] += stepWorld;
            largestStepWorld = max(largestStepWorld, abs(stepWorld));
        }
        isConverged = largestStepWorld <= stepToleranceWorld;
    }
    if (isConverged == false)
    {
#line 924 "wave_edge_diffraction.lusl"
        return WaveQuery::Ready;
    }
    float3 points[3];
    bool isEdgeConducting[3] = LudusWaveEdgeDiffractionZero5();
    bool isAnyConducting = false;
    float previousDepthWorld = 0.0f;
    for (uint index = 0u; index < count; index++)
    {
        if (((along[index] <= 0.0f) || (along[index] >= lengths[index])) || (IsFiniteBits(along[index]) == false))
        {
#line 933 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 934 "wave_edge_diffraction.lusl"
        points[index] = edges[index].BeginWorld + (tangents[index] * along[index]);
        float3 pointOffsetWorld = points[index] - connection.SourceWorld;
        float depthWorld = dot(pointOffsetWorld, connection.DirectionWorld);
        float3 radialWorld = pointOffsetWorld - (connection.DirectionWorld * depthWorld);
        float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + (connection.EnvelopeSlope * depthWorld);
        if (((depthWorld <= previousDepthWorld) || (depthWorld >= connection.DistanceWorld)) || (IsInsideWaveEdgeEnvelope(connection, radialWorld, envelopeRadiusWorld) == false))
        {
            return WaveQuery::Ready;
        }
#line 942 "wave_edge_diffraction.lusl"
        previousDepthWorld = depthWorld;
        float edgeCoordinate = along[index] / lengths[index];
        uint corners = candidates.Corners[chosen[index]];
        uint faceCount = edges[index].FaceCount;
        edges[index].FaceCount = 0u;
#line 948 "wave_edge_diffraction.lusl"
        isEdgeConducting[index] = isConducting;
        for (uint face = 0u; face < faceCount; face++)
        {
            float3 weights = float3(0.0f);
            weights[GetUtdChainCorner(corners, face, 0u)] = 1.0f - edgeCoordinate;
            weights[GetUtdChainCorner(corners, face, 1u)] = edgeCoordinate;
            uint triangle = (face == 0u) ? candidates.Triangles[chosen[index]].x : candidates.Triangles[chosen[index]].y;
            if (IsWaveTriangleCovered(scene, triangle, weights.yz) == true)
            {
                edges[index].FaceDirectionsWorld[edges[index].FaceCount] = edges[index].FaceDirectionsWorld[face];
                edges[index].FaceCount++;
                isEdgeConducting[index] = (isEdgeConducting[index] == true) && (IsWaveTriangleConducting(scene, triangle) == true);
            }
        }
#line 963 "wave_edge_diffraction.lusl"
        if (edges[index].FaceCount == 0u)
        {
#line 964 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 965 "wave_edge_diffraction.lusl"
        isAnyConducting = (isAnyConducting == true) || (isEdgeConducting[index] == true);
    }
#line 969 "wave_edge_diffraction.lusl"
    float amplitude = 1.0f;
    if (isPlaneWave == false)
    {
#line 971 "wave_edge_diffraction.lusl"
        amplitude = length(receiverWorld - sourceWorld);
    }
#line 972 "wave_edge_diffraction.lusl"
    float pathDifferenceWorld = 0.0f;
    float2 coefficients[3];
    float2 slopes[3];
#line 976 "wave_edge_diffraction.lusl"
    float2 reflections[3];
    float2 reflectionSlopes[3];
    float3 sourceDirections[3];
    float3 receiverDirections[3];
    float sourceRadii[3] = LudusWaveEdgeDiffractionZero4();
    float receiverRadii[3];
    float firstCurvature = 0.0f;
    float secondCurvature = 0.0f;
    float edgePlaneCurvature = 0.0f;
    float3 incidentDirection = connection.DirectionWorld;
    float previousDistanceWorld = 0.0f;
    for (uint index = 0u; index < count; index++)
    {
        float3 tangent = tangents[index];
        if ((index == 0u) && (isPlaneWave == false))
        {
            float3 incidentWorld = points[0u] - sourceWorld;
            float incidentLengthWorld = length(incidentWorld);
            incidentDirection = incidentWorld / incidentLengthWorld;
            amplitude /= incidentLengthWorld;
            float alongAxis = dot(incidentWorld, axisWorld);
            float3 acrossWorld = incidentWorld - (axisWorld * alongAxis);
            pathDifferenceWorld += dot(acrossWorld, acrossWorld) / (incidentLengthWorld + alongAxis);
            firstCurvature = 1.0f / incidentLengthWorld;
            secondCurvature = firstCurvature;
            edgePlaneCurvature = firstCurvature;
        }
        else
        {
#line 1003 "wave_edge_diffraction.lusl"
            if (index > 0u)
            {
                float3 acrossCone = cross(tangents[index - 1u], incidentDirection);
                float acrossLength = length(acrossCone);
                float3 inPlane = tangent - (incidentDirection * dot(tangent, incidentDirection));
                float inPlaneLength = length(inPlane);
                if ((acrossLength <= 0.0f) || (inPlaneLength <= 0.0f))
                {
#line 1010 "wave_edge_diffraction.lusl"
                    return WaveQuery::Ready;
                }
#line 1011 "wave_edge_diffraction.lusl"
                float coneCurvature = 1.0f / previousDistanceWorld;
                float planeCurvature = edgePlaneCurvature / (1.0f + (edgePlaneCurvature * previousDistanceWorld));
                float projection = dot(inPlane, acrossCone) / (inPlaneLength * acrossLength);
                firstCurvature = planeCurvature;
                secondCurvature = coneCurvature;
                edgePlaneCurvature = planeCurvature + (((coneCurvature - planeCurvature) * projection) * projection);
            }
        }
#line 1018 "wave_edge_diffraction.lusl"
        float3 nextWorld = ((index + 1u) < count) ? points[index + 1u] : receiverWorld;
        float3 diffractedWorld = nextWorld - points[index];
        float diffractedLengthWorld = length(diffractedWorld);
        if (diffractedLengthWorld <= 0.0f)
        {
#line 1022 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 1023 "wave_edge_diffraction.lusl"
        float3 diffractedDirection = diffractedWorld / diffractedLengthWorld;
        float3 sourceRadial = (tangent * dot(incidentDirection, tangent)) - incidentDirection;
        float3 receiverRadial = diffractedDirection - (tangent * dot(diffractedDirection, tangent));
        float sineIncidence = length(sourceRadial);
        float receiverSine = length(receiverRadial);
        if ((sineIncidence <= 0.0f) || (receiverSine <= 0.0f))
        {
#line 1029 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 1030 "wave_edge_diffraction.lusl"
        float firstSpread = 1.0f + (firstCurvature * diffractedLengthWorld);
        float secondSpread = 1.0f + (secondCurvature * diffractedLengthWorld);
        sourceDirections[index] = sourceRadial / sineIncidence;
        receiverDirections[index] = receiverRadial / receiverSine;
        float distanceParameterWorld = (((diffractedLengthWorld * sineIncidence) * sineIncidence) * (1.0f + (edgePlaneCurvature * diffractedLengthWorld))) / (firstSpread * secondSpread);
#line 1036 "wave_edge_diffraction.lusl"
        UtdEdgeField coefficient = ComposeUtdEdgeField(edges[index], tangent, sourceDirections[index], receiverDirections[index], along[index], distanceParameterWorld, 0.0f, 1.0f, connection.WavelengthWorld, true, isEdgeConducting[index], slopes[index], reflectionSlopes[index]);
#line 1049 "wave_edge_diffraction.lusl"
        if (coefficient.IsDiffracting == false)
        {
#line 1050 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 1051 "wave_edge_diffraction.lusl"
        coefficients[index] = coefficient.Field;
        reflections[index] = coefficient.ReflectionField;
        receiverRadii[index] = diffractedLengthWorld * receiverSine;
        if (index > 0u)
        {
#line 1055 "wave_edge_diffraction.lusl"
            sourceRadii[index] = previousDistanceWorld * sineIncidence;
        }
#line 1056 "wave_edge_diffraction.lusl"
        amplitude /= sqrt(firstSpread * secondSpread);
        float alongAxis = dot(diffractedWorld, axisWorld);
        float3 acrossWorld = diffractedWorld - (axisWorld * alongAxis);
        pathDifferenceWorld += dot(acrossWorld, acrossWorld) / (diffractedLengthWorld + alongAxis);
        incidentDirection = diffractedDirection;
        previousDistanceWorld = diffractedLengthWorld;
    }
    float2 chainCoefficient = float2(1.0f, 0.0f);
    for (uint index = 0u; index < count; index++)
    {
#line 1065 "wave_edge_diffraction.lusl"
        chainCoefficient = MultiplyWaveField(chainCoefficient, coefficients[index]);
    }
#line 1069 "wave_edge_diffraction.lusl"
    WaveJonesMatrix matrices[3];
    float2 orientations[3];
    WaveJonesMatrix chainMatrix = LudusWaveEdgeDiffractionZero6();
    chainMatrix.Isotropic = float2(1.0f, 0.0f);
    if (isAnyConducting == true)
    {
        for (uint index = 0u; index < count; index++)
        {
            orientations[index] = MeasureWaveEdgeOrientation(connection, tangents[index]);
            matrices[index].Isotropic = coefficients[index];
            matrices[index].Linear = (-reflections[index]) * orientations[index].x;
            matrices[index].Diagonal = (-reflections[index]) * orientations[index].y;
            matrices[index].Rotation = float2(0.0f);
            chainMatrix = MultiplyWaveJones(matrices[index], chainMatrix);
        }
    }
    float wavenumber = (2.0f * PI) / connection.WavelengthWorld;
    for (uint index = 0u; (index + 1u) < count; index++)
    {
        float3 rayWorld = points[index + 1u] - points[index];
        float rayLengthWorld = length(rayWorld);
        float3 across = cross(rayWorld / rayLengthWorld, tangents[index + 1u]);
        float acrossLength = length(across);
        if (acrossLength <= 0.0f)
        {
#line 1093 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
#line 1094 "wave_edge_diffraction.lusl"
        float3 normal = across / acrossLength;
        float receiverTurn = dot(cross(tangents[index], receiverDirections[index]), normal) / receiverRadii[index];
        float sourceTurn = (-dot(cross(tangents[index + 1u], sourceDirections[index + 1u]), normal)) / sourceRadii[index + 1u];
#line 1098 "wave_edge_diffraction.lusl"
        if (isAnyConducting == true)
        {
            WaveJonesMatrix receiverSlope;
            receiverSlope.Isotropic = slopes[index];
            receiverSlope.Linear = (-reflectionSlopes[index]) * orientations[index].x;
            receiverSlope.Diagonal = (-reflectionSlopes[index]) * orientations[index].y;
            receiverSlope.Rotation = float2(0.0f);
            WaveJonesMatrix sourceSlope;
            sourceSlope.Isotropic = slopes[index + 1u];
            sourceSlope.Linear = reflectionSlopes[index + 1u] * orientations[index + 1u].x;
            sourceSlope.Diagonal = reflectionSlopes[index + 1u] * orientations[index + 1u].y;
            sourceSlope.Rotation = float2(0.0f);
            WaveJonesMatrix pairMatrix = MultiplyWaveJones(sourceSlope, receiverSlope);
#line 1112 "wave_edge_diffraction.lusl"
            float pairScale = ((rayLengthWorld * receiverTurn) * sourceTurn) / wavenumber;
            pairMatrix.Isotropic = float2(pairMatrix.Isotropic.y, -pairMatrix.Isotropic.x) * pairScale;
            pairMatrix.Linear = float2(pairMatrix.Linear.y, -pairMatrix.Linear.x) * pairScale;
            pairMatrix.Diagonal = float2(pairMatrix.Diagonal.y, -pairMatrix.Diagonal.x) * pairScale;
            pairMatrix.Rotation = float2(pairMatrix.Rotation.y, -pairMatrix.Rotation.x) * pairScale;
#line 1118 "wave_edge_diffraction.lusl"
            for (uint other = 0u; other < index; other++)
            {
#line 1119 "wave_edge_diffraction.lusl"
                pairMatrix = MultiplyWaveJones(pairMatrix, matrices[(index - 1u) - other]);
            }
#line 1120 "wave_edge_diffraction.lusl"
            for (uint other = index + 2u; other < count; other++)
            {
#line 1121 "wave_edge_diffraction.lusl"
                pairMatrix = MultiplyWaveJones(matrices[other], pairMatrix);
            }
#line 1122 "wave_edge_diffraction.lusl"
            chainMatrix.Isotropic += pairMatrix.Isotropic;
            chainMatrix.Linear += pairMatrix.Linear;
            chainMatrix.Diagonal += pairMatrix.Diagonal;
            chainMatrix.Rotation += pairMatrix.Rotation;
            continue;
        }
        float2 pair = MultiplyWaveField(slopes[index], slopes[index + 1u]);
#line 1130 "wave_edge_diffraction.lusl"
        pair = float2(pair.y, -pair.x) * (((rayLengthWorld * receiverTurn) * sourceTurn) / wavenumber);
        for (uint other = 0u; other < count; other++)
        {
            if ((other != index) && (other != (index + 1u)))
            {
#line 1134 "wave_edge_diffraction.lusl"
                pair = MultiplyWaveField(pair, coefficients[other]);
            }
        }
#line 1136 "wave_edge_diffraction.lusl"
        chainCoefficient += pair;
    }
    float cycles = pathDifferenceWorld / connection.WavelengthWorld;
    float2 delay = MakeWavePhase(((-2.0f) * PI) * (cycles - floor(cycles)));
    float2 chainField = MultiplyWaveField(chainCoefficient * amplitude, delay);
    WaveJonesAnisotropy chainAnisotropy = LudusWaveEdgeDiffractionZero7();
    if (isAnyConducting == true)
    {
        chainField = MultiplyWaveField(chainMatrix.Isotropic * amplitude, delay);
        chainAnisotropy.Linear = MultiplyWaveField(chainMatrix.Linear * amplitude, delay);
        chainAnisotropy.Diagonal = MultiplyWaveField(chainMatrix.Diagonal * amplitude, delay);
        chainAnisotropy.Rotation = MultiplyWaveField(chainMatrix.Rotation * amplitude, delay);
        if ((((((IsFiniteBits(chainAnisotropy.Linear.x) == false) || (IsFiniteBits(chainAnisotropy.Linear.y) == false)) || (IsFiniteBits(chainAnisotropy.Diagonal.x) == false)) || (IsFiniteBits(chainAnisotropy.Diagonal.y) == false)) || (IsFiniteBits(chainAnisotropy.Rotation.x) == false)) || (IsFiniteBits(chainAnisotropy.Rotation.y) == false))
        {
#line 1151 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
    }
#line 1153 "wave_edge_diffraction.lusl"
    if ((IsFiniteBits(chainField.x) == false) || (IsFiniteBits(chainField.y) == false))
    {
#line 1154 "wave_edge_diffraction.lusl"
        return WaveQuery::Ready;
    }
#line 1157 "wave_edge_diffraction.lusl"
    float3 firstWorld = points[0u];
    float3 lastWorld = points[count - 1u];
    float3 incidentOriginWorld = GetWaveIncidentOriginWorld(rays, firstWorld);
    float3 incidentWorld = firstWorld - incidentOriginWorld;
    float3 diffractedWorld = receiverWorld - lastWorld;
    float incidentAxialWorld = dot(incidentWorld, rays.DirectionWorld);
    float diffractedAxialWorld = dot(diffractedWorld, rays.DirectionWorld);
    float beyondLegWorld = rays.DistanceWorld - rays.LegEndWorld;
    if (((rays.LegBeginWorld > 0.0f) && (incidentAxialWorld <= 0.0f)) || ((beyondLegWorld > 0.0f) && (diffractedAxialWorld <= 0.0f)))
    {
#line 1166 "wave_edge_diffraction.lusl"
        return WaveQuery::Ready;
    }
#line 1167 "wave_edge_diffraction.lusl"
    float incidentNearWorld = (rays.LegBeginWorld > 0.0f) ? (rays.EndpointEscapeWorld + ((rays.LegBeginWorld * length(incidentWorld)) / incidentAxialWorld)) : rays.EndpointEscapeWorld;
#line 1171 "wave_edge_diffraction.lusl"
    float diffractedMarginWorld = (beyondLegWorld > 0.0f) ? (rays.EndpointEscapeWorld + ((beyondLegWorld * length(diffractedWorld)) / diffractedAxialWorld)) : rays.EndpointEscapeWorld;
#line 1174 "wave_edge_diffraction.lusl"
    for (uint segment = 0u; segment <= ((2u * count) - 1u); segment++)
    {
        uint pointIndex = segment / 2u;
        uint2 excluded = candidates.Triangles[chosen[pointIndex]];
        float3 pointWorld = points[pointIndex];
        float3 beginWorld = pointWorld;
        float3 endWorld = receiverWorld;
        float nearWorld = 0.0f;
        float marginWorld = 0.0f;
        if ((segment % 2u) == 0u)
        {
            beginWorld = (pointIndex == 0u) ? incidentOriginWorld : ((points[pointIndex - 1u] + pointWorld) * 0.5f);
            endWorld = pointWorld;
            nearWorld = (pointIndex == 0u) ? incidentNearWorld : 0.0f;
        }
        else
        {
#line 1189 "wave_edge_diffraction.lusl"
            if ((pointIndex + 1u) < count)
            {
                endWorld = (pointWorld + points[pointIndex + 1u]) * 0.5f;
            }
            else
            {
                marginWorld = diffractedMarginWorld;
            }
        }
#line 1197 "wave_edge_diffraction.lusl"
        bool isClear;
        WaveQuery status = IsWaveSegmentClear(scene, beginWorld, endWorld, nearWorld, marginWorld, excluded, isClear);
        if (status != WaveQuery::Ready)
        {
#line 1200 "wave_edge_diffraction.lusl"
            return status;
        }
#line 1201 "wave_edge_diffraction.lusl"
        if (isClear == false)
        {
#line 1202 "wave_edge_diffraction.lusl"
            return WaveQuery::Ready;
        }
    }
#line 1204 "wave_edge_diffraction.lusl"
    inoutField += chainField;
    inoutAnisotropy.Linear += chainAnisotropy.Linear;
    inoutAnisotropy.Diagonal += chainAnisotropy.Diagonal;
    inoutAnisotropy.Rotation += chainAnisotropy.Rotation;
    return WaveQuery::Ready;
}
#line 1212 "wave_edge_diffraction.lusl"
WaveQuery AddUtdChainFields(SceneContext scene, WaveEdgeConnection connection, UtdChainCandidates candidates, inout float2 inoutField, bool isConducting, inout WaveJonesAnisotropy inoutAnisotropy)
{
#line 1219 "wave_edge_diffraction.lusl"
    uint longest = min(WAVE_UTD_MAX_CHAIN_EDGES, candidates.Count);
    for (uint count = 2u; count <= longest; count++)
    {
        uint3 chosen = uint3(0u, 1u, 2u);
        bool hasNext = true;
        while (hasNext == true)
        {
            bool isOrdered = true;
            for (uint index = 1u; index < count; index++)
            {
#line 1228 "wave_edge_diffraction.lusl"
                isOrdered = (isOrdered == true) && ((candidates.Corners[chosen[index]] >> WAVE_UTD_REGION_SHIFT) > (candidates.Corners[chosen[index - 1u]] >> WAVE_UTD_REGION_SHIFT));
            }
            if (isOrdered == true)
            {
                WaveQuery status = AddUtdChainSequenceField(scene, connection, candidates, chosen, count, inoutField, isConducting, inoutAnisotropy);
#line 1240 "wave_edge_diffraction.lusl"
                if (status != WaveQuery::Ready)
                {
#line 1241 "wave_edge_diffraction.lusl"
                    return status;
                }
            }
#line 1243 "wave_edge_diffraction.lusl"
            hasNext = false;
            for (uint position = count; (position > 0u) && (hasNext == false); position--)
            {
                uint index = position - 1u;
                if (chosen[index] < ((candidates.Count - count) + index))
                {
                    chosen[index]++;
                    for (uint later = index + 1u; later < count; later++)
                    {
#line 1251 "wave_edge_diffraction.lusl"
                        chosen[later] = chosen[later - 1u] + 1u;
                    }
#line 1252 "wave_edge_diffraction.lusl"
                    hasNext = true;
                }
            }
        }
    }
    return WaveQuery::Ready;
}
// clang-format on
