// Generated from wave_connection.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// See wave_connection.cpp for attribution, declared Gaussian-mode coupling and the scalar paraxial departure, and
// wave_edge_diffraction.cpp for the UTD edge operator included at the end of this file.
// All FFT propagation, geometry coverage and coherent accumulation execute here on the GPU.
// Astigmatic relays: see WaveAstigmatism and the functions after MakeWaveLegEnvelopeCone in wave_connection.cpp for the
// declared mode and its attribution (Kogelnik and Li 1966; Arnaud and Kogelnik 1969). A transverse map is
// (xx, xy, yx, yy) by rows, and a symmetric matrix (xx, xy, yy).
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_connection_layout.h"
#include "wave_scene_queries.slang"
#include "wave_field.slang"
#include "wave_polarization.slang"
#include "wave_edge_diffraction.slang"
typealias LudusWaveConnectionArray143 = uint[256];
typealias LudusWaveConnectionArray151 = float3[9];
typealias LudusWaveConnectionArray152 = float[9];
int LudusWaveConnectionWrap0(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
ConeTriangleIntersection LudusWaveConnectionZero1()
{
    ConeTriangleIntersection value;
    value.IsHit = false;
    value.NearWorld = 0.0f;
    value.FarWorld = 0.0f;
    value.NearBarycentric = float3(0.0f);
    value.FarBarycentric = float3(0.0f);
    return value;
}
LudusWaveConnectionArray151 LudusWaveConnectionZero2()
{
    LudusWaveConnectionArray151 value;
    for (uint i = 0u; i < 9u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
LudusWaveConnectionArray152 LudusWaveConnectionZero3()
{
    LudusWaveConnectionArray152 value;
    for (uint i = 0u; i < 9u; ++i)
    {
        value[i] = 0.0f;
    }
    return value;
}
WaveConnectionChain LudusWaveConnectionZero4()
{
    WaveConnectionChain value;
    value.BeginWorld = LudusWaveConnectionZero2();
    value.EndWorld = LudusWaveConnectionZero2();
    value.DirectionWorld = LudusWaveConnectionZero2();
    value.LengthWorld = LudusWaveConnectionZero3();
    value.RefractiveIndex = LudusWaveConnectionZero3();
    value.ReflectedEntryMask = 0u;
    value.LegCount = 0u;
    value.IsDistantSource = false;
    return value;
}
EllipticalCone LudusWaveConnectionZero5()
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
WaveLegAstigmatism LudusWaveConnectionZero6()
{
    WaveLegAstigmatism value;
    value.SourceWorld = float3(0.0f);
    value.ReceiverWorld = float3(0.0f);
    value.IsAstigmatic = false;
    return value;
}
LudusWaveConnectionArray143 LudusWaveConnectionZero7()
{
    LudusWaveConnectionArray143 value;
    for (uint i = 0u; i < 256u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
WaveInteractionRegion LudusWaveConnectionZero8()
{
    WaveInteractionRegion value;
    value.Frustum = LudusWaveConnectionZero5();
    value.Triangles = LudusWaveConnectionZero7();
    value.TriangleCount = 0u;
    return value;
}
#line 4 "wave_connection.lusl"
static const uint WAVE_CONNECTION_REFERENCE_STACK_SIZE = 64u;
static const uint WAVE_CONNECTION_WAVE_CONNECTION_CELLS = 256u;
static const uint WAVE_CONNECTION_WAVE_CONNECTION_LEGS = 9u;
static const uint WAVE_CONNECTION_WAVE_REGION_TRIANGLES = 256u;
#line 108 "wave_connection.lusl"
static const float WAVE_CONNECTION_FRAME_HELPER_COSINE = 0.9f;
static const float WAVE_CONNECTION_MAX_WAVELENGTH_TO_DISTANCE = 1.0f / 32.0f;
static const float WAVE_CONNECTION_UNIT_TOLERANCE = 0.000001f;
struct WaveConnectionGrid
{
    float2 Values[256];
};
#line 133 "wave_connection.lusl"
float2 ComputeWaveFieldSquareRoot(float2 value)
{
    return PackWaveField(ComputeComplexSquareRoot32(ToWaveComplex(value)));
}
void TransformWaveLine(inout WaveConnectionGrid inoutGrid, uint offset, uint stride, bool isInverse)
{
    uint reversed = 0u;
    for (uint index = 1u; index < 16u; index++)
    {
        uint bit = 8u;
        while ((reversed & bit) != 0u)
        {
            reversed ^= bit;
            bit >>= 1u;
        }
        reversed ^= bit;
        if (index < reversed)
        {
            float2 saved = inoutGrid.Values[offset + (index * stride)];
            inoutGrid.Values[offset + (index * stride)] = inoutGrid.Values[offset + (reversed * stride)];
            inoutGrid.Values[offset + (reversed * stride)] = saved;
        }
    }
    for (uint length = 2u; length <= 16u; length *= 2u)
    {
        float2 step = MakeWavePhase((((isInverse == true) ? 2.0f : (-2.0f)) * PI) / float(length));
        for (uint first = 0u; first < 16u; first += length)
        {
            float2 twiddle = float2(1.0f, 0.0f);
            for (uint index = 0u; index < (length / 2u); index++)
            {
                uint left = offset + ((first + index) * stride);
                uint right = left + ((length / 2u) * stride);
                float2 value = MultiplyWaveField(inoutGrid.Values[right], twiddle);
                float2 original = inoutGrid.Values[left];
                inoutGrid.Values[left] = original + value;
                inoutGrid.Values[right] = original - value;
                twiddle = MultiplyWaveField(twiddle, step);
            }
        }
    }
    if (isInverse == true)
    {
        for (uint index = 0u; index < 16u; index++)
        {
#line 177 "wave_connection.lusl"
            inoutGrid.Values[offset + (index * stride)] /= 16.0f;
        }
    }
}
#line 180 "wave_connection.lusl"
void TransformWaveGrid(inout WaveConnectionGrid inoutGrid, bool isInverse)
{
    for (uint row = 0u; row < 16u; row++)
    {
#line 183 "wave_connection.lusl"
        TransformWaveLine(inoutGrid, row * 16u, 1u, isInverse);
    }
#line 184 "wave_connection.lusl"
    for (uint column = 0u; column < 16u; column++)
    {
#line 185 "wave_connection.lusl"
        TransformWaveLine(inoutGrid, column, 16u, isInverse);
    }
}
#line 189 "wave_connection.lusl"
[noinline]
void PropagateWaveGrid(inout WaveConnectionGrid inoutGrid, float distanceWorld, float wavelengthWorld, float2 halfWidthWorld, float3 distanceMatrixWorld, bool isAstigmatic)
{
#line 196 "wave_connection.lusl"
    TransformWaveGrid(inoutGrid, false);
    for (uint y = 0u; y < 16u; y++)
    {
        float frequencyY = float((y <= 8u) ? int(y) : LudusWaveConnectionWrap0(int(y), 16)) / (2.0f * halfWidthWorld.y);
#line 201 "wave_connection.lusl"
        for (uint x = 0u; x < 16u; x++)
        {
            float frequencyX = float((x <= 8u) ? int(x) : LudusWaveConnectionWrap0(int(x), 16)) / (2.0f * halfWidthWorld.x);
#line 207 "wave_connection.lusl"
            float phase = (isAstigmatic == true) ? (((-PI) * wavelengthWorld) * ((((distanceMatrixWorld.x * frequencyX) * frequencyX) + (((2.0f * distanceMatrixWorld.y) * frequencyX) * frequencyY)) + ((distanceMatrixWorld.z * frequencyY) * frequencyY))) : ((((-PI) * wavelengthWorld) * distanceWorld) * ((frequencyX * frequencyX) + (frequencyY * frequencyY)));
#line 213 "wave_connection.lusl"
            uint cell = (y * 16u) + x;
            inoutGrid.Values[cell] = MultiplyWaveField(inoutGrid.Values[cell], MakeWavePhase(phase));
        }
    }
    TransformWaveGrid(inoutGrid, true);
}
float2 EvaluateWaveGaussian(float radiusSquaredWorld, float distanceWorld, float sigmaWorldSquared, float wavenumber)
{
    float correlation = distanceWorld / wavenumber;
    float denominator = (sigmaWorldSquared * sigmaWorldSquared) + (correlation * correlation);
    float amplitude = exp(((-radiusSquaredWorld) * sigmaWorldSquared) / (2.0f * denominator));
    float2 normalization = float2(sigmaWorldSquared * sigmaWorldSquared, (-sigmaWorldSquared) * correlation) / denominator;
#line 226 "wave_connection.lusl"
    return amplitude * MultiplyWaveField(normalization, MakeWavePhase((radiusSquaredWorld * correlation) / (2.0f * denominator)));
}
#line 229 "wave_connection.lusl"
bool IsWavePointBlocked(SceneContext scene, WaveInteractionRegion region, float2 positionPlaneWorld)
{
    float3 axisXWorld = region.Frustum.AxisXWorld;
    float3 axisYWorld = cross(region.Frustum.DirectionWorld, axisXWorld);
    for (uint slot = 0u; slot < region.TriangleCount; slot++)
    {
        uint triangleIndex = region.Triangles[slot];
        TriangleData triangle = GetTriangle(scene, triangleIndex);
        float3 first = triangle.Position0World - region.Frustum.OriginWorld;
        float3 second = triangle.Position1World - region.Frustum.OriginWorld;
        float3 third = triangle.Position2World - region.Frustum.OriginWorld;
        float2 a = float2(dot(first, axisXWorld), dot(first, axisYWorld)) - positionPlaneWorld;
        float2 b = float2(dot(second, axisXWorld), dot(second, axisYWorld)) - positionPlaneWorld;
        float2 c = float2(dot(third, axisXWorld), dot(third, axisYWorld)) - positionPlaneWorld;
        float3 weights = float3(ComputeDifferenceOfProducts(b.x, c.y, b.y, c.x), ComputeDifferenceOfProducts(c.x, a.y, c.y, a.x), ComputeDifferenceOfProducts(a.x, b.y, a.y, b.x));
#line 246 "wave_connection.lusl"
        float sum = (weights.x + weights.y) + weights.z;
        bool hasNegative = any(weights < float3(0.0f)) == true;
        bool hasPositive = any(weights > float3(0.0f)) == true;
        if ((sum == 0.0f) || ((hasNegative == true) && (hasPositive == true)))
        {
#line 250 "wave_connection.lusl"
            continue;
        }
#line 251 "wave_connection.lusl"
        if (IsWaveTriangleCovered(scene, triangleIndex, weights.yz / sum) == true)
        {
#line 252 "wave_connection.lusl"
            return true;
        }
    }
#line 254 "wave_connection.lusl"
    return false;
}
#line 257 "wave_connection.lusl"
static const uint WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE = 4294967295u;
#line 259 "wave_connection.lusl"
[noinline]
WaveQuery TraceWaveBallistic(SceneContext scene, EllipticalCone rayCone, uint2 excluded, out bool outIsBlocked)
{
    outIsBlocked = false;
    rayCone.RadiusWorld = 0.0f;
    rayCone.Slope = 0.0f;
#line 266 "wave_connection.lusl"
    rayCone.MinorToMajor = 1.0f;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    uint stack[64];
    uint stackCount = (nodeCount == 0u) ? 0u : 1u;
    stack[0u] = 0u;
    while (stackCount > 0u)
    {
        stackCount--;
        uint nodeIndex = stack[stackCount];
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if ((nodeIndex >= nodeCount) || (node.IsValid == false))
        {
#line 277 "wave_connection.lusl"
            return WaveQuery::Invalid;
        }
#line 278 "wave_connection.lusl"
        bool canIntersect;
        if (TryTestEllipticalConeBounds(rayCone, node.MinimumWorld, node.MaximumWorld, canIntersect) == false)
        {
#line 280 "wave_connection.lusl"
            return WaveQuery::Invalid;
        }
#line 281 "wave_connection.lusl"
        if (canIntersect == false)
        {
#line 282 "wave_connection.lusl"
            continue;
        }
#line 283 "wave_connection.lusl"
        if (node.TriangleCount == 0u)
        {
            if (stackCount > 62u)
            {
#line 286 "wave_connection.lusl"
                return WaveQuery::Invalid;
            }
#line 287 "wave_connection.lusl"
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
#line 298 "wave_connection.lusl"
                return WaveQuery::Invalid;
            }
#line 299 "wave_connection.lusl"
            if ((triangleIndex == excluded.x) || (triangleIndex == excluded.y))
            {
#line 300 "wave_connection.lusl"
                continue;
            }
#line 301 "wave_connection.lusl"
            ConeTriangle geometry;
            geometry.FirstWorld = triangle.Position0World;
            geometry.SecondWorld = triangle.Position1World;
            geometry.ThirdWorld = triangle.Position2World;
            ConeTriangleIntersection intersection = LudusWaveConnectionZero1();
            if (TryIntersectEllipticalConeTriangle(rayCone, geometry, intersection) == false)
            {
#line 307 "wave_connection.lusl"
                return WaveQuery::Invalid;
            }
#line 308 "wave_connection.lusl"
            if ((intersection.IsHit == true) && (IsWaveTriangleCovered(scene, triangleIndex, intersection.NearBarycentric.yz) == true))
            {
#line 311 "wave_connection.lusl"
                outIsBlocked = true;
                return WaveQuery::Ready;
            }
        }
    }
    return WaveQuery::Ready;
}
#line 319 "wave_connection.lusl"
[noinline]
WaveQuery EscapeWaveOrigin(SceneContext scene, EllipticalCone cone, float wavelengthWorld, bool shouldTraceBallistic, out float outDistanceWorld, out bool outIsBlocked, out bool outIsEntirelyBallistic)
{
#line 327 "wave_connection.lusl"
    float segmentEndWorld = cone.NearWorld;
    float previousWorld = segmentEndWorld;
    float maximumBallisticWorld = max(cone.NearWorld, min(cone.FarWorld, 65536.0f * wavelengthWorld));
#line 331 "wave_connection.lusl"
    outDistanceWorld = 0.0f;
    outIsBlocked = false;
    outIsEntirelyBallistic = false;
    for (uint attempt = 0u; attempt < 16u; attempt++)
    {
        EllipticalCone segment = cone;
        segment.NearWorld = previousWorld;
        segment.FarWorld = segmentEndWorld;
        if ((shouldTraceBallistic == true) && (segmentEndWorld > previousWorld))
        {
            WaveQuery status = TraceWaveBallistic(scene, segment, uint2(WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE), outIsBlocked);
#line 343 "wave_connection.lusl"
            if ((status != WaveQuery::Ready) || (outIsBlocked == true))
            {
#line 344 "wave_connection.lusl"
                return status;
            }
        }
#line 346 "wave_connection.lusl"
        segment.NearWorld = segmentEndWorld;
        segment.FarWorld = min(cone.FarWorld, segmentEndWorld + cone.NearWorld);
        bool hasHit;
        WaveQuery status = TestWaveInteraction(scene, segment, hasHit);
        if (status != WaveQuery::Ready)
        {
#line 351 "wave_connection.lusl"
            return status;
        }
#line 352 "wave_connection.lusl"
        if (hasHit == false)
        {
            outDistanceWorld = segmentEndWorld;
            return WaveQuery::Ready;
        }
        if (segmentEndWorld >= maximumBallisticWorld)
        {
            segment.NearWorld = segmentEndWorld;
            segment.FarWorld = cone.FarWorld;
            outIsEntirelyBallistic = true;
            if (shouldTraceBallistic == false)
            {
#line 363 "wave_connection.lusl"
                return WaveQuery::Ready;
            }
#line 364 "wave_connection.lusl"
            return TraceWaveBallistic(scene, segment, uint2(WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE), outIsBlocked);
        }
        previousWorld = segmentEndWorld;
        segmentEndWorld = min(maximumBallisticWorld, segmentEndWorld * 4.0f);
    }
    return WaveQuery::EscapeCapacity;
}
#line 373 "wave_connection.lusl"
struct WaveConnectionChain
{
    float3 BeginWorld[9];
#line 377 "wave_connection.lusl"
    float3 EndWorld[9];
    float3 DirectionWorld[9];
    float LengthWorld[9];
#line 381 "wave_connection.lusl"
    float RefractiveIndex[9];
#line 383 "wave_connection.lusl"
    uint ReflectedEntryMask;
    uint LegCount;
#line 388 "wave_connection.lusl"
    bool IsDistantSource;
};
#line 391 "wave_connection.lusl"
WaveConnectionChain MakeStraightWaveConnection(float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld)
{
#line 394 "wave_connection.lusl"
    WaveConnectionChain chain = LudusWaveConnectionZero4();
    chain.BeginWorld[0u] = sourceWorld;
    chain.EndWorld[0u] = receiverWorld;
    chain.DirectionWorld[0u] = directionWorld;
    chain.LengthWorld[0u] = distanceWorld;
    chain.RefractiveIndex[0u] = 1.0f;
    chain.LegCount = 1u;
    return chain;
}
#line 405 "wave_connection.lusl"
bool TryAppendWaveConnectionLeg(inout WaveConnectionChain inoutChain, float3 beginWorld, float3 endWorld, float refractiveIndex, bool isReflectedEntry)
{
#line 411 "wave_connection.lusl"
    float3 deltaWorld = endWorld - beginWorld;
    float lengthWorld = length(deltaWorld);
    if (((((((inoutChain.LegCount >= 9u) || (IsFiniteBits(beginWorld) == false)) || (IsFiniteBits(endWorld) == false)) || (IsFiniteBits(lengthWorld) == false)) || (lengthWorld <= 0.0f)) || (IsFiniteBits(refractiveIndex) == false)) || (refractiveIndex <= 0.0f))
    {
#line 416 "wave_connection.lusl"
        return false;
    }
#line 417 "wave_connection.lusl"
    uint leg = inoutChain.LegCount;
    inoutChain.BeginWorld[leg] = beginWorld;
    inoutChain.EndWorld[leg] = endWorld;
    inoutChain.DirectionWorld[leg] = deltaWorld / lengthWorld;
    inoutChain.LengthWorld[leg] = lengthWorld;
    inoutChain.RefractiveIndex[leg] = refractiveIndex;
    if (isReflectedEntry == true)
    {
#line 424 "wave_connection.lusl"
        inoutChain.ReflectedEntryMask |= 1u << (leg & 31u);
    }
#line 425 "wave_connection.lusl"
    inoutChain.LegCount = leg + 1u;
    return true;
}
#line 432 "wave_connection.lusl"
bool TryMakeDistantWaveSourceDistance(SceneContext scene, float3 originWorld, float3 towardLightWorld, float wavelengthWorld, out float outDistanceWorld)
{
#line 438 "wave_connection.lusl"
    float minimumWorld = 64.0f * wavelengthWorld;
    outDistanceWorld = minimumWorld;
    if (GetGeometryHierarchyNodeCount(scene) == 0u)
    {
#line 441 "wave_connection.lusl"
        return IsFiniteBits(minimumWorld);
    }
#line 442 "wave_connection.lusl"
    GeometryHierarchyNode root = GetGeometryHierarchyNode(scene, 0u);
    float3 centreWorld = (root.MinimumWorld + root.MaximumWorld) * 0.5f;
    float radiusWorld = length(root.MaximumWorld - centreWorld);
    if (((root.IsValid == false) || (IsFiniteBits(centreWorld) == false)) || (IsFiniteBits(radiusWorld) == false))
    {
#line 446 "wave_connection.lusl"
        return false;
    }
    float sphereDepthWorld = max(0.0f, dot(centreWorld - originWorld, towardLightWorld) + radiusWorld);
    float largestWorld = max(abs(originWorld.x), max(abs(originWorld.y), abs(originWorld.z)));
    float escapeWorld = max(2.0f * wavelengthWorld, 9.5367431640625e-7f * (largestWorld + sphereDepthWorld));
#line 452 "wave_connection.lusl"
    float sourceDistanceWorld = max(minimumWorld, sphereDepthWorld + (4.0f * escapeWorld));
    if (IsFiniteBits(sourceDistanceWorld) == false)
    {
#line 454 "wave_connection.lusl"
        return false;
    }
#line 455 "wave_connection.lusl"
    outDistanceWorld = sourceDistanceWorld;
    return true;
}
#line 460 "wave_connection.lusl"
bool TryMakeDistantWaveConnection(SceneContext scene, float3 receiverWorld, float3 towardLightWorld, float wavelengthWorld, out WaveConnectionChain outChain)
{
#line 466 "wave_connection.lusl"
    float distanceWorld;
    bool isPlaced = TryMakeDistantWaveSourceDistance(scene, receiverWorld, towardLightWorld, wavelengthWorld, distanceWorld);
#line 469 "wave_connection.lusl"
    float3 sourceWorld = receiverWorld + (towardLightWorld * distanceWorld);
    outChain = MakeStraightWaveConnection(sourceWorld, receiverWorld, -towardLightWorld, distanceWorld);
    outChain.IsDistantSource = true;
    return ((isPlaced == true) && (IsFiniteBits(sourceWorld) == true)) && (IsFiniteBits(towardLightWorld) == true);
}
#line 475 "wave_connection.lusl"
float3 MakeWaveConnectionAxis(float3 directionWorld)
{
    float3 helperWorld = (abs(directionWorld.y) < WAVE_CONNECTION_FRAME_HELPER_COSINE) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
#line 479 "wave_connection.lusl"
    return normalize(cross(helperWorld, directionWorld));
}
#line 484 "wave_connection.lusl"
float ComputeDistantCoherenceDeviation(float coherenceWidthWorld, float referenceWavelengthWorld)
{
    return (coherenceWidthWorld > 0.0f) ? (referenceWavelengthWorld / ((2.0f * PI) * coherenceWidthWorld)) : 0.0f;
}
#line 491 "wave_connection.lusl"
float3 SampleDistantCoherenceDirection(float3 towardLightWorld, float deviationRadians, float2 sample)
{
    if (deviationRadians <= 0.0f)
    {
#line 494 "wave_connection.lusl"
        return towardLightWorld;
    }
#line 495 "wave_connection.lusl"
    float3 axisXWorld = MakeWaveConnectionAxis(towardLightWorld);
    float3 axisYWorld = cross(towardLightWorld, axisXWorld);
    float radius = deviationRadians * sqrt((-2.0f) * log(1.0f - sample.x));
    float angle = (2.0f * PI) * sample.y;
    return normalize((towardLightWorld + (axisXWorld * (radius * cos(angle)))) + (axisYWorld * (radius * sin(angle))));
}
#line 505 "wave_connection.lusl"
bool TryCarryWaveConnectionFrame(float3 incidentWorld, float3 outgoingWorld, bool isReflected, inout float3 inoutAxisXWorld, inout float inoutHandedness)
{
#line 511 "wave_connection.lusl"
    float3 axisWorld = inoutAxisXWorld;
    if (isReflected == true)
    {
        float3 normalWorld = incidentWorld - outgoingWorld;
        float normalLength = length(normalWorld);
        if ((normalLength <= 0.0f) || (IsFiniteBits(normalLength) == false))
        {
#line 517 "wave_connection.lusl"
            return false;
        }
#line 518 "wave_connection.lusl"
        float3 unitNormalWorld = normalWorld / normalLength;
        axisWorld -= unitNormalWorld * (2.0f * dot(axisWorld, unitNormalWorld));
        inoutHandedness = -inoutHandedness;
    }
    else
    {
        float cosine = dot(incidentWorld, outgoingWorld);
        float3 rotationWorld = cross(incidentWorld, outgoingWorld);
        float sine = length(rotationWorld);
        if (((cosine <= 0.0f) || (IsFiniteBits(cosine) == false)) || (IsFiniteBits(sine) == false))
        {
#line 528 "wave_connection.lusl"
            return false;
        }
#line 529 "wave_connection.lusl"
        if (sine > 0.0f)
        {
            float3 unitAxisWorld = rotationWorld / sine;
            axisWorld = ((axisWorld * cosine) + (cross(unitAxisWorld, axisWorld) * sine)) + (unitAxisWorld * (dot(unitAxisWorld, axisWorld) * (1.0f - cosine)));
        }
    }
#line 536 "wave_connection.lusl"
    axisWorld -= outgoingWorld * dot(axisWorld, outgoingWorld);
    float axisLength = length(axisWorld);
    if ((axisLength <= 0.0f) || (IsFiniteBits(axisLength) == false))
    {
#line 539 "wave_connection.lusl"
        return false;
    }
#line 540 "wave_connection.lusl"
    inoutAxisXWorld = axisWorld / axisLength;
    return true;
}
#line 545 "wave_connection.lusl"
WaveQuery MeasureWaveConnectionChain(WaveConnectionChain chain, float wavelengthWorld, out float outDistanceWorld, out float outEndpointEscapeWorld, out float outRoundoffWorld)
{
#line 551 "wave_connection.lusl"
    outDistanceWorld = 0.0f;
    outEndpointEscapeWorld = 0.0f;
    outRoundoffWorld = 0.0f;
    if ((((chain.LegCount == 0u) || (chain.LegCount > 9u)) || (IsFiniteBits(wavelengthWorld) == false)) || (wavelengthWorld < 1e-9f))
    {
        return WaveQuery::Invalid;
    }
#line 557 "wave_connection.lusl"
    float effectiveDistanceWorld = 0.0f;
    float geometricLengthWorld = 0.0f;
    float coordinateMagnitudeWorld = 0.0f;
    for (uint leg = 0u; leg < chain.LegCount; leg++)
    {
        float3 beginWorld = chain.BeginWorld[leg];
        float3 endWorld = chain.EndWorld[leg];
        float3 directionWorld = chain.DirectionWorld[leg];
        if ((((((((IsFiniteBits(beginWorld) == false) || (IsFiniteBits(endWorld) == false)) || (IsFiniteBits(directionWorld) == false)) || (IsFiniteBits(chain.LengthWorld[leg]) == false)) || (chain.LengthWorld[leg] <= 0.0f)) || (IsFiniteBits(chain.RefractiveIndex[leg]) == false)) || (chain.RefractiveIndex[leg] <= 0.0f)) || (abs(dot(directionWorld, directionWorld) - 1.0f) > WAVE_CONNECTION_UNIT_TOLERANCE))
        {
#line 570 "wave_connection.lusl"
            return WaveQuery::Invalid;
        }
#line 571 "wave_connection.lusl"
        effectiveDistanceWorld += chain.LengthWorld[leg] / chain.RefractiveIndex[leg];
        geometricLengthWorld += chain.LengthWorld[leg];
        coordinateMagnitudeWorld = max(coordinateMagnitudeWorld, max(max(abs(beginWorld.x), max(abs(beginWorld.y), abs(beginWorld.z))), max(abs(endWorld.x), max(abs(endWorld.y), abs(endWorld.z)))));
    }
#line 577 "wave_connection.lusl"
    if ((IsFiniteBits(effectiveDistanceWorld) == false) || ((wavelengthWorld / effectiveDistanceWorld) > WAVE_CONNECTION_MAX_WAVELENGTH_TO_DISTANCE))
    {
        return WaveQuery::Invalid;
    }
#line 580 "wave_connection.lusl"
    float coordinateScaleWorld = max(geometricLengthWorld, coordinateMagnitudeWorld);
    float requiredEscapeWorld = max(2.0f * wavelengthWorld, 9.5367431640625e-7f * coordinateScaleWorld);
#line 583 "wave_connection.lusl"
    if ((2.0f * requiredEscapeWorld) >= effectiveDistanceWorld)
    {
#line 584 "wave_connection.lusl"
        return WaveQuery::Invalid;
    }
#line 585 "wave_connection.lusl"
    outDistanceWorld = effectiveDistanceWorld;
    outEndpointEscapeWorld = requiredEscapeWorld;
    outRoundoffWorld = 9.5367431640625e-7f * coordinateScaleWorld;
    return WaveQuery::Ready;
}
#line 593 "wave_connection.lusl"
struct WaveEnvelope
{
    float SourceRadiusWorld;
    float Slope;
};
WaveEnvelope MakeWaveEnvelope(float sigmaWorldSquared, float distanceWorld, bool isDistantSource)
{
    WaveEnvelope envelope;
    envelope.SourceRadiusWorld = 3.0f * sqrt(sigmaWorldSquared);
    envelope.Slope = envelope.SourceRadiusWorld / distanceWorld;
    if (isDistantSource == true)
    {
#line 606 "wave_connection.lusl"
        envelope.SourceRadiusWorld *= sqrt(2.0f);
        envelope.Slope = 0.0f;
    }
    return envelope;
}
#line 612 "wave_connection.lusl"
float ComputeWaveEnvelopeRadius(WaveEnvelope envelope, float depthWorld)
{
    return envelope.SourceRadiusWorld + (envelope.Slope * depthWorld);
}
#line 618 "wave_connection.lusl"
EllipticalCone MakeWaveLegEnvelopeCone(WaveEnvelope envelope, WaveConnectionChain chain, uint leg, float3 axisXWorld, float legStartReducedWorld)
{
#line 624 "wave_connection.lusl"
    EllipticalCone cone = LudusWaveConnectionZero5();
    cone.OriginWorld = chain.BeginWorld[leg];
    cone.DirectionWorld = chain.DirectionWorld[leg];
    cone.AxisXWorld = axisXWorld;
    cone.RadiusWorld = ComputeWaveEnvelopeRadius(envelope, legStartReducedWorld);
    cone.Slope = envelope.Slope / chain.RefractiveIndex[leg];
    cone.MinorToMajor = 1.0f;
    return cone;
}
#line 636 "wave_connection.lusl"
float4 MultiplyWaveMaps(float4 first, float4 second)
{
    return float4((first.x * second.x) + (first.y * second.z), (first.x * second.y) + (first.y * second.w), (first.z * second.x) + (first.w * second.z), (first.z * second.y) + (first.w * second.w));
}
#line 644 "wave_connection.lusl"
float3 TransformWaveSymmetric(float4 map, float3 value)
{
    float2 first = float2((map.x * value.x) + (map.y * value.y), (map.x * value.y) + (map.y * value.z));
    float2 second = float2((map.z * value.x) + (map.w * value.y), (map.z * value.y) + (map.w * value.z));
    return float3((first.x * map.x) + (first.y * map.y), (first.x * map.z) + (first.y * map.w), (second.x * map.z) + (second.y * map.w));
}
#line 653 "wave_connection.lusl"
float3 ComputeWaveInverseGram(float4 map)
{
    float determinant = (map.x * map.w) - (map.y * map.z);
    return float3((map.w * map.w) + (map.y * map.y), -((map.w * map.z) + (map.y * map.x)), (map.z * map.z) + (map.x * map.x)) / (determinant * determinant);
}
#line 659 "wave_connection.lusl"
float ComputeWaveSymmetricDeterminant(float3 value)
{
    return (value.x * value.z) - (value.y * value.y);
}
float3 InvertWaveSymmetric(float3 value)
{
    return float3(value.z, -value.y, value.x) / ComputeWaveSymmetricDeterminant(value);
}
#line 668 "wave_connection.lusl"
float EvaluateWaveBilinear(float3 value, float2 first, float2 second)
{
    return (first.x * ((value.x * second.x) + (value.y * second.y))) + (first.y * ((value.y * second.x) + (value.z * second.y)));
}
#line 673 "wave_connection.lusl"
struct WaveAstigmatism
{
#line 676 "wave_connection.lusl"
    float4 SourceToLeg;
#line 678 "wave_connection.lusl"
    float3 DistanceWorld;
    bool IsAstigmatic;
};
WaveAstigmatism MakeStigmaticWaveAstigmatism()
{
    WaveAstigmatism astigmatism;
    astigmatism.SourceToLeg = float4(1.0f, 0.0f, 0.0f, 1.0f);
    astigmatism.DistanceWorld = float3(0.0f);
    astigmatism.IsAstigmatic = false;
    return astigmatism;
}
#line 691 "wave_connection.lusl"
void EnterWaveAstigmaticLeg(WaveConnectionChain chain, uint leg, float3 axisXWorld, float handedness, inout WaveAstigmatism inoutAstigmatism)
{
#line 697 "wave_connection.lusl"
    float incidentIndex = chain.RefractiveIndex[leg - 1u];
    float outgoingIndex = chain.RefractiveIndex[leg];
    if (((chain.ReflectedEntryMask & (1u << (leg & 31u))) != 0u) || (incidentIndex == outgoingIndex))
    {
#line 700 "wave_connection.lusl"
        return;
    }
#line 701 "wave_connection.lusl"
    float3 incidentWorld = chain.DirectionWorld[leg - 1u];
    float3 outgoingWorld = chain.DirectionWorld[leg];
    float3 rotationWorld = cross(incidentWorld, outgoingWorld);
    if (dot(rotationWorld, rotationWorld) <= 0.0f)
    {
#line 705 "wave_connection.lusl"
        return;
    }
    float3 normalWorld = (incidentWorld * incidentIndex) - (outgoingWorld * outgoingIndex);
    float normalLength = length(normalWorld);
    if ((normalLength <= 0.0f) || (IsFiniteBits(normalLength) == false))
    {
#line 710 "wave_connection.lusl"
        return;
    }
#line 711 "wave_connection.lusl"
    float3 unitNormalWorld = normalWorld / normalLength;
    float incidentCosine = abs(dot(incidentWorld, unitNormalWorld));
    float outgoingCosine = abs(dot(outgoingWorld, unitNormalWorld));
    float3 tangentialWorld = unitNormalWorld - (incidentWorld * dot(unitNormalWorld, incidentWorld));
    float tangentialLength = length(tangentialWorld);
    if (((incidentCosine <= 0.0f) || (tangentialLength <= 0.0f)) || (IsFiniteBits(tangentialLength) == false))
    {
#line 717 "wave_connection.lusl"
        return;
    }
#line 718 "wave_connection.lusl"
    float stretch = (outgoingCosine / incidentCosine) - 1.0f;
    float2 tangent = float2(dot(tangentialWorld, axisXWorld), handedness * dot(tangentialWorld, cross(incidentWorld, axisXWorld))) / tangentialLength;
#line 722 "wave_connection.lusl"
    float shear = (stretch * tangent.x) * tangent.y;
    float4 interfaceMap = float4(1.0f + ((stretch * tangent.x) * tangent.x), shear, shear, 1.0f + ((stretch * tangent.y) * tangent.y));
#line 725 "wave_connection.lusl"
    inoutAstigmatism.SourceToLeg = MultiplyWaveMaps(interfaceMap, inoutAstigmatism.SourceToLeg);
    inoutAstigmatism.IsAstigmatic = true;
}
#line 729 "wave_connection.lusl"
void AdvanceWaveAstigmatism(float reducedLengthWorld, inout WaveAstigmatism inoutAstigmatism)
{
    if (inoutAstigmatism.IsAstigmatic == false)
    {
        inoutAstigmatism.DistanceWorld.xz += reducedLengthWorld;
        return;
    }
    inoutAstigmatism.DistanceWorld += ComputeWaveInverseGram(inoutAstigmatism.SourceToLeg) * reducedLengthWorld;
}
#line 739 "wave_connection.lusl"
float3 ComputeWaveAstigmaticDistance(WaveAstigmatism legStart, float legStartReducedWorld, float reducedDepthWorld)
{
    return legStart.DistanceWorld + (ComputeWaveInverseGram(legStart.SourceToLeg) * (reducedDepthWorld - legStartReducedWorld));
}
#line 746 "wave_connection.lusl"
WaveAstigmatism MeasureWaveAstigmatism(WaveConnectionChain chain)
{
    WaveAstigmatism astigmatism = MakeStigmaticWaveAstigmatism();
    float3 axisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0u]);
    float handedness = 1.0f;
    for (uint leg = 0u; leg < chain.LegCount; leg++)
    {
        if (leg > 0u)
        {
            EnterWaveAstigmaticLeg(chain, leg, axisXWorld, handedness, astigmatism);
            if (TryCarryWaveConnectionFrame(chain.DirectionWorld[leg - 1u], chain.DirectionWorld[leg], (chain.ReflectedEntryMask & (1u << (leg & 31u))) != 0u, axisXWorld, handedness) == false)
            {
#line 761 "wave_connection.lusl"
                break;
            }
        }
#line 763 "wave_connection.lusl"
        AdvanceWaveAstigmatism(chain.LengthWorld[leg] / chain.RefractiveIndex[leg], astigmatism);
    }
    return astigmatism;
}
#line 768 "wave_connection.lusl"
struct WaveLegAstigmatism
{
    float3 SourceWorld;
    float3 ReceiverWorld;
    bool IsAstigmatic;
};
WaveLegAstigmatism MakeWaveLegAstigmatism(WaveAstigmatism legStart, WaveAstigmatism total, float refractiveIndex, float handedness, float2 depthsReducedWorld)
{
#line 780 "wave_connection.lusl"
    WaveLegAstigmatism astigmatism = LudusWaveConnectionZero6();
    if (total.IsAstigmatic == false)
    {
#line 782 "wave_connection.lusl"
        return astigmatism;
    }
#line 783 "wave_connection.lusl"
    float3 crossBasis = float3(1.0f, handedness, 1.0f);
    float3 sourceDepth = TransformWaveSymmetric(legStart.SourceToLeg, legStart.DistanceWorld) * crossBasis;
    float3 totalDepth = TransformWaveSymmetric(legStart.SourceToLeg, total.DistanceWorld) * crossBasis;
    astigmatism.SourceWorld = (sourceDepth - float3(depthsReducedWorld.x, 0.0f, depthsReducedWorld.x)) * refractiveIndex;
    astigmatism.ReceiverWorld = ((totalDepth - float3(depthsReducedWorld.y, 0.0f, depthsReducedWorld.y)) * refractiveIndex) - astigmatism.SourceWorld;
#line 789 "wave_connection.lusl"
    astigmatism.IsAstigmatic = true;
    return astigmatism;
}
#line 793 "wave_connection.lusl"
float3 EncloseWaveEllipseSum(float3 first, float3 second)
{
    float secondTrace = second.x + second.z;
    if (secondTrace <= 0.0f)
    {
#line 797 "wave_connection.lusl"
        return first;
    }
#line 798 "wave_connection.lusl"
    float ratio = sqrt(secondTrace / (first.x + first.z));
    return (first * (1.0f + ratio)) + (second * (1.0f + (1.0f / ratio)));
}
#line 803 "wave_connection.lusl"
EllipticalCone MakeWaveAstigmaticLegEnvelopeCone(WaveConnectionChain chain, uint leg, float3 axisXWorld, WaveLegAstigmatism astigmatism, float2 depthsReducedWorld, float wavenumber)
{
#line 810 "wave_connection.lusl"
    float refractiveIndex = chain.RefractiveIndex[leg];
    float virtualWavenumber = refractiveIndex * wavenumber;
    float virtualDistanceWorld = refractiveIndex * depthsReducedWorld.y;
    float3 waist = (astigmatism.SourceWorld + astigmatism.ReceiverWorld) + float3(virtualDistanceWorld, 0.0f, virtualDistanceWorld);
#line 815 "wave_connection.lusl"
    float deviationsSquared = 9.0f;
    float3 footprint = waist * (deviationsSquared / virtualWavenumber);
    float3 inverseWaist = InvertWaveSymmetric(waist);
    float startWorld = refractiveIndex * depthsReducedWorld.x;
    float endWorld = startWorld + chain.LengthWorld[leg];
    float3 nearEllipse = footprint * 2.0f;
    float3 farEllipse = nearEllipse;
    if (chain.IsDistantSource == false)
    {
        float3 nearSpread = astigmatism.SourceWorld + float3(startWorld, 0.0f, startWorld);
        float3 farSpread = astigmatism.SourceWorld + float3(endWorld, 0.0f, endWorld);
        float growthScale = deviationsSquared / virtualWavenumber;
        nearEllipse = EncloseWaveEllipseSum(footprint, TransformWaveSymmetric(float4(nearSpread.xy, nearSpread.yz), inverseWaist) * growthScale);
#line 830 "wave_connection.lusl"
        farEllipse = EncloseWaveEllipseSum(footprint, TransformWaveSymmetric(float4(farSpread.xy, farSpread.yz), inverseWaist) * growthScale);
    }
#line 834 "wave_connection.lusl"
    float farDeterminant = ComputeWaveSymmetricDeterminant(farEllipse);
    float mixed = ((farEllipse.x * nearEllipse.z) + (farEllipse.z * nearEllipse.x)) - ((2.0f * farEllipse.y) * nearEllipse.y);
    float discriminant = max(0.0f, (mixed * mixed) - ((4.0f * farDeterminant) * ComputeWaveSymmetricDeterminant(nearEllipse)));
    float nearScale = sqrt((mixed + sqrt(discriminant)) / (2.0f * farDeterminant));
    float mean = (farEllipse.x + farEllipse.z) * 0.5f;
    float halfDifference = (farEllipse.x - farEllipse.z) * 0.5f;
    float radius = sqrt((halfDifference * halfDifference) + (farEllipse.y * farEllipse.y));
#line 844 "wave_connection.lusl"
    float doubledAngle = (halfDifference == 0.0f) ? ((farEllipse.y > 0.0f) ? (0.5f * PI) : ((farEllipse.y < 0.0f) ? ((-0.5f) * PI) : 0.0f)) : atan2(farEllipse.y, halfDifference);
#line 846 "wave_connection.lusl"
    float angle = doubledAngle * 0.5f;
    float majorWorld = sqrt(mean + radius);
    EllipticalCone cone = LudusWaveConnectionZero5();
    cone.OriginWorld = chain.BeginWorld[leg];
    cone.DirectionWorld = chain.DirectionWorld[leg];
    cone.AxisXWorld = (axisXWorld * cos(angle)) + (cross(chain.DirectionWorld[leg], axisXWorld) * sin(angle));
    cone.RadiusWorld = majorWorld * nearScale;
    cone.Slope = (nearScale < 1.0f) ? ((majorWorld * (1.0f - nearScale)) / chain.LengthWorld[leg]) : 0.0f;
    cone.MinorToMajor = min(1.0f, max(0.001f, sqrt(max(0.0f, (mean - radius) / (mean + radius)))));
#line 856 "wave_connection.lusl"
    return cone;
}
#line 860 "wave_connection.lusl"
[noinline]
WaveQuery EvaluateWaveChainConnection(SceneContext scene, WaveConnectionChain chain, float wavelengthWorld, inout float2 inoutField)
{
#line 865 "wave_connection.lusl"
    float distanceWorld;
    float endpointEscapeWorld;
    float roundoffWorld;
    WaveQuery measured = MeasureWaveConnectionChain(chain, wavelengthWorld, distanceWorld, endpointEscapeWorld, roundoffWorld);
#line 870 "wave_connection.lusl"
    if (measured != WaveQuery::Ready)
    {
#line 871 "wave_connection.lusl"
        return measured;
    }
#line 872 "wave_connection.lusl"
    float wavenumber = (2.0f * PI) / wavelengthWorld;
    float sigmaWorldSquared = distanceWorld / wavenumber;
    WaveEnvelope envelope = MakeWaveEnvelope(sigmaWorldSquared, distanceWorld, chain.IsDistantSource);
#line 877 "wave_connection.lusl"
    float waistDepthWorld = (chain.IsDistantSource == true) ? distanceWorld : 0.0f;
#line 880 "wave_connection.lusl"
    float halfWidthWorld = 3.0f * sqrt(2.0f * sigmaWorldSquared);
#line 882 "wave_connection.lusl"
    WaveAstigmatism total = MeasureWaveAstigmatism(chain);
    bool isAstigmatic = total.IsAstigmatic;
    float2 halfWidthsWorld = float2(halfWidthWorld);
    if (isAstigmatic == true)
    {
#line 886 "wave_connection.lusl"
        halfWidthsWorld = 3.0f * sqrt((2.0f * total.DistanceWorld.xz) / wavenumber);
    }
#line 887 "wave_connection.lusl"
    WaveAstigmatism walker = MakeStigmaticWaveAstigmatism();
    float3 fieldDistanceMatrixWorld = float3(0.0f);
    float3 axisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0u]);
    float handedness = 1.0f;
    WaveConnectionGrid grid;
    bool hasField = false;
    float fieldDistanceWorld = 0.0f;
    float legStartWorld = 0.0f;
    uint interaction = 0u;
    for (uint leg = 0u; leg < chain.LegCount; leg++)
    {
        if (leg > 0u)
        {
#line 899 "wave_connection.lusl"
            EnterWaveAstigmaticLeg(chain, leg, axisXWorld, handedness, walker);
        }
#line 900 "wave_connection.lusl"
        if ((leg > 0u) && (TryCarryWaveConnectionFrame(chain.DirectionWorld[leg - 1u], chain.DirectionWorld[leg], (chain.ReflectedEntryMask & (1u << (leg & 31u))) != 0u, axisXWorld, handedness) == false))
        {
#line 905 "wave_connection.lusl"
            return WaveQuery::Invalid;
        }
#line 906 "wave_connection.lusl"
        float refractiveIndex = chain.RefractiveIndex[leg];
        float legLengthWorld = chain.LengthWorld[leg];
        float legStartReducedWorld = legStartWorld;
        legStartWorld += legLengthWorld / refractiveIndex;
        WaveAstigmatism legStart = walker;
        AdvanceWaveAstigmatism(legLengthWorld / refractiveIndex, walker);
#line 913 "wave_connection.lusl"
        if ((2.0f * endpointEscapeWorld) >= legLengthWorld)
        {
#line 914 "wave_connection.lusl"
            continue;
        }
#line 915 "wave_connection.lusl"
        float2 depthsReducedWorld = float2(legStartReducedWorld, distanceWorld);
        EllipticalCone cone = (isAstigmatic == true) ? MakeWaveAstigmaticLegEnvelopeCone(chain, leg, axisXWorld, MakeWaveLegAstigmatism(legStart, total, refractiveIndex, handedness, depthsReducedWorld), depthsReducedWorld, wavenumber) : MakeWaveLegEnvelopeCone(envelope, chain, leg, axisXWorld, legStartReducedWorld);
#line 926 "wave_connection.lusl"
        cone.NearWorld = endpointEscapeWorld;
        cone.FarWorld = legLengthWorld - cone.NearWorld;
        float sourceEscapeWorld;
        bool isBlocked;
        bool isEntirelyBallistic;
        WaveQuery escapeStatus = EscapeWaveOrigin(scene, cone, wavelengthWorld, true, sourceEscapeWorld, isBlocked, isEntirelyBallistic);
#line 933 "wave_connection.lusl"
        if (escapeStatus != WaveQuery::Ready)
        {
#line 934 "wave_connection.lusl"
            return escapeStatus;
        }
#line 935 "wave_connection.lusl"
        if (isBlocked == true)
        {
            inoutField = float2(0.0f);
            return WaveQuery::Ready;
        }
        if (isEntirelyBallistic == true)
        {
#line 941 "wave_connection.lusl"
            continue;
        }
        EllipticalCone reverse = cone;
        reverse.OriginWorld = chain.EndWorld[leg];
        reverse.DirectionWorld = -chain.DirectionWorld[leg];
        reverse.RadiusWorld = cone.RadiusWorld + (cone.Slope * legLengthWorld);
        reverse.Slope = 0.0f;
        float receiverEscapeWorld;
        escapeStatus = EscapeWaveOrigin(scene, reverse, wavelengthWorld, true, receiverEscapeWorld, isBlocked, isEntirelyBallistic);
#line 956 "wave_connection.lusl"
        if (escapeStatus != WaveQuery::Ready)
        {
#line 957 "wave_connection.lusl"
            return escapeStatus;
        }
#line 958 "wave_connection.lusl"
        if (isBlocked == true)
        {
            inoutField = float2(0.0f);
            return WaveQuery::Ready;
        }
        if (isEntirelyBallistic == true)
        {
#line 964 "wave_connection.lusl"
            continue;
        }
#line 965 "wave_connection.lusl"
        cone.NearWorld = sourceEscapeWorld;
        cone.FarWorld = max(cone.NearWorld, legLengthWorld - receiverEscapeWorld);
        for (; interaction < 64u; interaction++)
        {
            WaveInteractionRegion region = LudusWaveConnectionZero8();
            WaveQuery status = (cone.NearWorld < cone.FarWorld) ? FindWaveInteractionRegion(scene, cone, region) : WaveQuery::Ready;
#line 972 "wave_connection.lusl"
            if (status != WaveQuery::Ready)
            {
#line 973 "wave_connection.lusl"
                return status;
            }
#line 974 "wave_connection.lusl"
            if (region.TriangleCount == 0u)
            {
#line 975 "wave_connection.lusl"
                break;
            }
            region.Frustum.AxisXWorld = axisXWorld;
            float screenDistanceWorld = (region.Frustum.NearWorld * 0.5f) + (region.Frustum.FarWorld * 0.5f);
            if (chain.LegCount > 1u)
            {
#line 982 "wave_connection.lusl"
                float nearReducedWorld = legStartReducedWorld + (region.Frustum.NearWorld / refractiveIndex);
                float nearRadiusWorld = (isAstigmatic == true) ? (cone.RadiusWorld + (cone.Slope * region.Frustum.NearWorld)) : ComputeWaveEnvelopeRadius(envelope, nearReducedWorld);
#line 985 "wave_connection.lusl"
                float farReducedWorld = max(nearReducedWorld, min(distanceWorld - endpointEscapeWorld, nearReducedWorld + (2.0f * nearRadiusWorld)));
#line 988 "wave_connection.lusl"
                screenDistanceWorld = (nearReducedWorld * 0.5f) + (farReducedWorld * 0.5f);
            }
#line 992 "wave_connection.lusl"
            float3 screenMatrixWorld = float3(0.0f);
            float2 beamInverseXX = float2(0.0f);
            float2 beamInverseXY = float2(0.0f);
            float2 beamInverseYY = float2(0.0f);
            float2 beamNormalization = float2(0.0f);
            if (isAstigmatic == true)
            {
                screenMatrixWorld = ComputeWaveAstigmaticDistance(legStart, legStartReducedWorld, screenDistanceWorld);
                if (hasField == false)
                {
                    float3 waist = total.DistanceWorld;
                    float3 depth = (chain.IsDistantSource == true) ? (screenMatrixWorld - waist) : screenMatrixWorld;
                    float2 determinant = MultiplyWaveField(float2(waist.x, depth.x), float2(waist.z, depth.z)) - MultiplyWaveField(float2(waist.y, depth.y), float2(waist.y, depth.y));
#line 1006 "wave_connection.lusl"
                    float2 scale = DivideWaveField(float2(wavenumber, 0.0f), determinant);
                    beamInverseXX = MultiplyWaveField(float2(waist.z, depth.z), scale);
                    beamInverseXY = -MultiplyWaveField(float2(waist.y, depth.y), scale);
                    beamInverseYY = MultiplyWaveField(float2(waist.x, depth.x), scale);
                    beamNormalization = ComputeWaveFieldSquareRoot(DivideWaveField(float2(ComputeWaveSymmetricDeterminant(waist), 0.0f), determinant));
                }
            }
#line 1014 "wave_connection.lusl"
            float transmission[256];
            uint blockedCount = 0u;
            for (uint y = 0u; y < 16u; y++)
            {
                for (uint x = 0u; x < 16u; x++)
                {
                    float positionXWorld = (((2.0f * float(x)) / 16.0f) - 1.0f) * halfWidthsWorld.x;
                    float positionYWorld = (((2.0f * float(y)) / 16.0f) - 1.0f) * halfWidthsWorld.y;
                    uint cell = (y * 16u) + x;
                    uint coveredSamples = 0u;
                    float cellWidthWorld = (2.0f * halfWidthsWorld.x) / 16.0f;
                    float cellHeightWorld = (2.0f * halfWidthsWorld.y) / 16.0f;
                    for (uint sampleY = 0u; sampleY < 2u; sampleY++)
                    {
                        for (uint sampleX = 0u; sampleX < 2u; sampleX++)
                        {
                            float offsetXWorld = (((float(sampleX) + 0.5f) / 2.0f) - 0.5f) * cellWidthWorld;
#line 1032 "wave_connection.lusl"
                            float offsetYWorld = (((float(sampleY) + 0.5f) / 2.0f) - 0.5f) * cellHeightWorld;
#line 1036 "wave_connection.lusl"
                            float2 legPlaneWorld = float2(positionXWorld + offsetXWorld, positionYWorld + offsetYWorld);
                            if (isAstigmatic == true)
                            {
#line 1038 "wave_connection.lusl"
                                legPlaneWorld = float2(dot(legStart.SourceToLeg.xy, legPlaneWorld), dot(legStart.SourceToLeg.zw, legPlaneWorld));
                            }
                            coveredSamples += (IsWavePointBlocked(scene, region, float2(legPlaneWorld.x, legPlaneWorld.y * handedness)) == true) ? 1u : 0u;
                        }
                    }
#line 1048 "wave_connection.lusl"
                    transmission[cell] = 1.0f - (float(coveredSamples) / 4.0f);
                    blockedCount += coveredSamples;
                    if ((hasField == false) && (isAstigmatic == true))
                    {
                        float2 exponent = ((beamInverseXX * (positionXWorld * positionXWorld)) + (beamInverseXY * ((2.0f * positionXWorld) * positionYWorld))) + (beamInverseYY * (positionYWorld * positionYWorld));
#line 1055 "wave_connection.lusl"
                        grid.Values[cell] = MultiplyWaveField(beamNormalization, PackWaveField(ComputeComplexExponential32(ToWaveComplex((-0.5f) * exponent))));
                    }
                    else
                    {
                        if (hasField == false)
                        {
#line 1060 "wave_connection.lusl"
                            grid.Values[cell] = EvaluateWaveGaussian((positionXWorld * positionXWorld) + (positionYWorld * positionYWorld), screenDistanceWorld - waistDepthWorld, sigmaWorldSquared, wavenumber);
                        }
                    }
                }
            }
#line 1067 "wave_connection.lusl"
            if (blockedCount == 1024u)
            {
                inoutField = float2(0.0f);
                return WaveQuery::Ready;
            }
            if (blockedCount > 0u)
            {
                if (hasField == true)
                {
#line 1075 "wave_connection.lusl"
                    PropagateWaveGrid(grid, screenDistanceWorld - fieldDistanceWorld, wavelengthWorld, halfWidthsWorld, screenMatrixWorld - fieldDistanceMatrixWorld, isAstigmatic);
                }
#line 1081 "wave_connection.lusl"
                for (uint cell = 0u; cell < 256u; cell++)
                {
                    grid.Values[cell] *= transmission[cell];
                }
                hasField = true;
                fieldDistanceWorld = screenDistanceWorld;
                fieldDistanceMatrixWorld = screenMatrixWorld;
            }
            float nextNearWorld = asfloat(asuint(region.Frustum.FarWorld) + 1u);
            cone.NearWorld = min(cone.FarWorld, nextNearWorld);
            if ((cone.FarWorld - cone.NearWorld) > (2.0f * wavelengthWorld))
            {
                EllipticalCone escape = cone;
                escape.OriginWorld = chain.BeginWorld[leg] + (chain.DirectionWorld[leg] * cone.NearWorld);
                escape.RadiusWorld = cone.RadiusWorld + (cone.Slope * cone.NearWorld);
                escape.FarWorld = cone.FarWorld - cone.NearWorld;
                escape.NearWorld = min(escape.FarWorld, endpointEscapeWorld);
                float escapedWorld;
                WaveQuery escaped = EscapeWaveOrigin(scene, escape, wavelengthWorld, true, escapedWorld, isBlocked, isEntirelyBallistic);
#line 1106 "wave_connection.lusl"
                if (escaped != WaveQuery::Ready)
                {
#line 1107 "wave_connection.lusl"
                    return escaped;
                }
#line 1108 "wave_connection.lusl"
                if (isBlocked == true)
                {
                    inoutField = float2(0.0f);
                    return WaveQuery::Ready;
                }
                cone.NearWorld = (isEntirelyBallistic == true) ? cone.FarWorld : min(cone.FarWorld, cone.NearWorld + escapedWorld);
            }
        }
#line 1117 "wave_connection.lusl"
        if (interaction == 64u)
        {
#line 1118 "wave_connection.lusl"
            return WaveQuery::PropagationCapacity;
        }
        interaction++;
    }
    if (hasField == false)
    {
        inoutField = float2(1.0f, 0.0f);
        return WaveQuery::Ready;
    }
    PropagateWaveGrid(grid, distanceWorld - fieldDistanceWorld, wavelengthWorld, halfWidthsWorld, total.DistanceWorld - fieldDistanceMatrixWorld, isAstigmatic);
#line 1134 "wave_connection.lusl"
    float2 propagatedField = grid.Values[136u];
#line 1136 "wave_connection.lusl"
    float2 normalization = EvaluateWaveGaussian(0.0f, distanceWorld - waistDepthWorld, sigmaWorldSquared, wavenumber);
    if (all(normalization == float2(0.0f)) == true)
    {
#line 1138 "wave_connection.lusl"
        return WaveQuery::Invalid;
    }
#line 1139 "wave_connection.lusl"
    float2 result = DivideWaveField(propagatedField, normalization);
    if ((IsFiniteBits(result.x) == false) || (IsFiniteBits(result.y) == false))
    {
#line 1141 "wave_connection.lusl"
        return WaveQuery::Invalid;
    }
#line 1142 "wave_connection.lusl"
    inoutField = result;
    return WaveQuery::Ready;
}
#line 1146 "wave_connection.lusl"
WaveQuery EvaluateWaveConnectionToReceiver(SceneContext scene, float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld, float wavelengthWorld, inout float2 inoutField)
{
#line 1154 "wave_connection.lusl"
    return EvaluateWaveChainConnection(scene, MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld), wavelengthWorld, inoutField);
}
#line 1161 "wave_connection.lusl"
WaveQuery EvaluateWaveConnection(SceneContext scene, float3 sourceWorld, float3 directionWorld, float distanceWorld, float wavelengthWorld, inout float2 inoutField)
{
#line 1168 "wave_connection.lusl"
    return EvaluateWaveConnectionToReceiver(scene, sourceWorld, sourceWorld + (directionWorld * distanceWorld), directionWorld, distanceWorld, wavelengthWorld, inoutField);
}
// clang-format on
