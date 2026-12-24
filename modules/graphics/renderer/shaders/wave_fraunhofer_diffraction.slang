// Generated from wave_fraunhofer_diffraction.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU Fraunhofer edge connection operator; included by wave_edge_diffraction.slang. See
// wave_fraunhofer_diffraction.cpp for the declared field, attribution (Steinberg et al. 2024, "A Free-Space
// Diffraction BSDF", Eqs. 17, 22, 23, 26 and 27; Steinberg and Pharr 2026, Section 5.2.2) and departures. Edge
// enumeration, coverage classification, segmentation, visibility and coherent accumulation execute here on the
// GPU, mirroring the CPU oracle.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_relay.slang"
typealias LudusWaveFraunhoferDiffractionArray149 = uint[2];
typealias LudusWaveFraunhoferDiffractionArray150 = WaveEdgeSide[2];
LudusWaveFraunhoferDiffractionArray149 LudusWaveFraunhoferDiffractionZero0()
{
    LudusWaveFraunhoferDiffractionArray149 value;
    for (uint i = 0u; i < 2u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
LudusWaveFraunhoferDiffractionArray150 LudusWaveFraunhoferDiffractionZero1()
{
    LudusWaveFraunhoferDiffractionArray150 value;
    for (uint i = 0u; i < 2u; ++i)
    {
        value[i] = WaveEdgeSide(0u);
    }
    return value;
}
#line 3 "wave_fraunhofer_diffraction.lusl"
static const uint WAVE_FRAUNHOFER_DIFFRACTION_WAVE_REGION_TRIANGLES = 256u;
static const uint WAVE_FRAUNHOFER_DIFFRACTION_EDGE_FACES = 2u;
#line 112 "wave_fraunhofer_diffraction.lusl"
static const float WAVE_FRAUNHOFER_SERIES_FIRST = 1.0f / 6.0f;
static const float WAVE_FRAUNHOFER_SERIES_SECOND = 1.0f / 60.0f;
static const float WAVE_FRAUNHOFER_SERIES_THIRD = 1.0f / 1680.0f;
static const float WAVE_FRAUNHOFER_SERIES_FOURTH = 1.0f / 90720.0f;
#line 117 "wave_fraunhofer_diffraction.lusl"
static const float WAVE_FRAUNHOFER_HALF = 0.5f;
#line 119 "wave_fraunhofer_diffraction.lusl"
static const uint WAVE_FRAUNHOFER_WALK_DIRECTIONS = 2u;
#line 122 "wave_fraunhofer_diffraction.lusl"
enum class WaveEdgeSide : uint
{
    None = 0u,
    ObstacleLeft = 1u,
    ObstacleRight = 2u,
};
#line 129 "wave_fraunhofer_diffraction.lusl"
float EvaluateFraunhoferLinearWeight(float halfPhase)
{
    if (abs(halfPhase) < 0.5f)
    {
        float square = halfPhase * halfPhase;
        return halfPhase * ((-WAVE_FRAUNHOFER_SERIES_FIRST) + (square * (WAVE_FRAUNHOFER_SERIES_SECOND + (square * ((-WAVE_FRAUNHOFER_SERIES_THIRD) + (square * WAVE_FRAUNHOFER_SERIES_FOURTH))))));
    }
#line 139 "wave_fraunhofer_diffraction.lusl"
    return (cos(halfPhase) - (sin(halfPhase) / halfPhase)) / (2.0f * halfPhase);
}
#line 142 "wave_fraunhofer_diffraction.lusl"
float2 EvaluateFraunhoferKernel(WaveEdgeConnection connection, float depthWorld)
{
    float wavenumber = (2.0f * PI) / connection.WavelengthWorld;
    float correlationWorldSquared = (depthWorld - connection.WaistDepthWorld) / wavenumber;
    float denominator = (connection.SigmaWorldSquared * connection.SigmaWorldSquared) + (correlationWorldSquared * correlationWorldSquared);
#line 148 "wave_fraunhofer_diffraction.lusl"
    return float2(connection.SigmaWorldSquared / denominator, (correlationWorldSquared / denominator) + (wavenumber / (connection.DistanceWorld - depthWorld)));
}
#line 152 "wave_fraunhofer_diffraction.lusl"
struct WaveComplexSymmetric
{
    float2 XX;
    float2 XY;
    float2 YY;
};
#line 159 "wave_fraunhofer_diffraction.lusl"
float2 EvaluateWaveComplexQuadratic(WaveComplexSymmetric value, float2 position)
{
    return ((value.XX * (position.x * position.x)) + (value.XY * ((2.0f * position.x) * position.y))) + (value.YY * (position.y * position.y));
}
#line 165 "wave_fraunhofer_diffraction.lusl"
WaveComplexSymmetric EvaluateAstigmaticFraunhoferKernel(WaveEdgeConnection connection, float depthWorld)
{
    float3 source = connection.Astigmatism.SourceWorld;
    float3 receiver = connection.Astigmatism.ReceiverWorld;
    float distanceWorld = connection.DistanceWorld;
    float3 waist = (source + receiver) + float3(distanceWorld, 0.0f, distanceWorld);
    float3 depth = (source + float3(depthWorld, 0.0f, depthWorld)) - ((connection.IsDistantSource == true) ? waist : float3(0.0f));
#line 173 "wave_fraunhofer_diffraction.lusl"
    float2 determinant = MultiplyWaveField(float2(waist.x, depth.x), float2(waist.z, depth.z)) - MultiplyWaveField(float2(waist.y, depth.y), float2(waist.y, depth.y));
#line 175 "wave_fraunhofer_diffraction.lusl"
    float wavenumber = (2.0f * PI) / connection.WavelengthWorld;
    float2 scale = DivideWaveField(float2(wavenumber, 0.0f), determinant);
    float3 remaining = receiver + float3(distanceWorld - depthWorld, 0.0f, distanceWorld - depthWorld);
    float3 receiverInverse = InvertWaveSymmetric(remaining) * wavenumber;
    WaveComplexSymmetric kernel;
    kernel.XX = MultiplyWaveField(float2(waist.z, depth.z), scale) - float2(0.0f, receiverInverse.x);
    kernel.XY = (-MultiplyWaveField(float2(waist.y, depth.y), scale)) - float2(0.0f, receiverInverse.y);
    kernel.YY = MultiplyWaveField(float2(waist.x, depth.x), scale) - float2(0.0f, receiverInverse.z);
    return kernel;
}
#line 186 "wave_fraunhofer_diffraction.lusl"
struct FraunhoferLine
{
    float2 TangentFrustum;
    float OffsetWorld;
    float BeginAlongWorld;
    float EndAlongWorld;
    float BeginDepthWorld;
    float EndDepthWorld;
};
#line 196 "wave_fraunhofer_diffraction.lusl"
float2 SampleFraunhoferKernel(WaveEdgeConnection connection, FraunhoferLine line, float alongWorld)
{
    float fraction = (alongWorld - line.BeginAlongWorld) / (line.EndAlongWorld - line.BeginAlongWorld);
    float depthWorld = line.BeginDepthWorld + ((line.EndDepthWorld - line.BeginDepthWorld) * fraction);
    if (connection.Astigmatism.IsAstigmatic == true)
    {
        float2 normal = float2(-line.TangentFrustum.y, line.TangentFrustum.x);
        float2 exponent = EvaluateWaveComplexQuadratic(EvaluateAstigmaticFraunhoferKernel(connection, depthWorld), (normal * line.OffsetWorld) + (line.TangentFrustum * alongWorld));
#line 205 "wave_fraunhofer_diffraction.lusl"
        return float2(exp((-exponent.x) * 0.5f), (-exponent.y) * 0.5f);
    }
    float2 kernel = EvaluateFraunhoferKernel(connection, depthWorld);
    float radiusSquaredWorld = (line.OffsetWorld * line.OffsetWorld) + (alongWorld * alongWorld);
    return float2(exp(((-kernel.x) * radiusSquaredWorld) * 0.5f), (kernel.y * radiusSquaredWorld) * 0.5f);
}
#line 212 "wave_fraunhofer_diffraction.lusl"
float2 EvaluateWaveComplexCross(WaveComplexSymmetric value, float2 tangent)
{
    return ((value.YY - value.XX) * (tangent.x * tangent.y)) + (value.XY * ((tangent.x * tangent.x) - (tangent.y * tangent.y)));
}
#line 218 "wave_fraunhofer_diffraction.lusl"
float2 MeasureFraunhoferArc(float2 first, float2 last)
{
    float2 forward = DivideWaveField(float2(1.0f - last.y, last.x), float2(1.0f - first.y, first.x));
    float2 backward = DivideWaveField(float2(1.0f + last.y, -last.x), float2(1.0f + first.y, -first.x));
    return float2(log(ComputeComplexMagnitude32(ToWaveComplex(forward))) - log(ComputeComplexMagnitude32(ToWaveComplex(backward))), ComputeComplexPhase32(ToWaveComplex(forward)) - ComputeComplexPhase32(ToWaveComplex(backward)));
}
#line 227 "wave_fraunhofer_diffraction.lusl"
float2 EvaluateFraunhoferSegment(WaveEdgeConnection connection, FraunhoferLine line, WaveEdgeSide side, float beginWorld, float endWorld)
{
#line 233 "wave_fraunhofer_diffraction.lusl"
    float heightWorld = (side == WaveEdgeSide::ObstacleLeft) ? (-line.OffsetWorld) : line.OffsetWorld;
    if (heightWorld == 0.0f)
    {
        if ((beginWorld <= 0.0f) && (0.0f < endWorld))
        {
#line 237 "wave_fraunhofer_diffraction.lusl"
            return float2((connection.IsBallisticBlocked == true) ? WAVE_FRAUNHOFER_HALF : (-WAVE_FRAUNHOFER_HALF), 0.0f);
        }
#line 238 "wave_fraunhofer_diffraction.lusl"
        return float2(0.0f);
    }
    float distanceWorld = abs(heightWorld);
    float heightSign = (heightWorld < 0.0f) ? (-1.0f) : 1.0f;
    float angle = heightSign * (atan2(endWorld, distanceWorld) - atan2(beginWorld, distanceWorld));
    if (angle == 0.0f)
    {
#line 244 "wave_fraunhofer_diffraction.lusl"
        return float2(0.0f);
    }
#line 245 "wave_fraunhofer_diffraction.lusl"
    float2 first = SampleFraunhoferKernel(connection, line, beginWorld);
    float2 last = SampleFraunhoferKernel(connection, line, endWorld);
    float2 middle = SampleFraunhoferKernel(connection, line, (beginWorld + endWorld) * 0.5f);
    float halfPhase = (last.y - first.y) * 0.5f;
    float mean = (first.x + last.x) * 0.5f;
    float change = last.x - first.x;
    float2 wave = float2(mean * EvaluateWaveSinc(halfPhase), (-change) * EvaluateFraunhoferLinearWeight(halfPhase));
    if (connection.Astigmatism.IsAstigmatic == true)
    {
#line 256 "wave_fraunhofer_diffraction.lusl"
        float fraction = (((beginWorld + endWorld) * 0.5f) - line.BeginAlongWorld) / (line.EndAlongWorld - line.BeginAlongWorld);
#line 258 "wave_fraunhofer_diffraction.lusl"
        WaveComplexSymmetric kernel = EvaluateAstigmaticFraunhoferKernel(connection, line.BeginDepthWorld + ((line.EndDepthWorld - line.BeginDepthWorld) * fraction));
#line 261 "wave_fraunhofer_diffraction.lusl"
        float2 along = EvaluateWaveComplexQuadratic(kernel, line.TangentFrustum);
        float2 crossTerm = EvaluateWaveComplexCross(kernel, line.TangentFrustum);
        float2 determinant = MultiplyWaveField(kernel.XX, kernel.YY) - MultiplyWaveField(kernel.XY, kernel.XY);
        float2 scale = DivideWaveField(float2(1.0f, 0.0f), ComputeWaveFieldSquareRoot(determinant) * distanceWorld);
#line 266 "wave_fraunhofer_diffraction.lusl"
        float splitWorld = min(endWorld, max(beginWorld, -DivideWaveField(crossTerm * line.OffsetWorld, along).x));
        float2 arc = MeasureFraunhoferArc(MultiplyWaveField((along * beginWorld) + (crossTerm * line.OffsetWorld), scale), MultiplyWaveField((along * splitWorld) + (crossTerm * line.OffsetWorld), scale)) + MeasureFraunhoferArc(MultiplyWaveField((along * splitWorld) + (crossTerm * line.OffsetWorld), scale), MultiplyWaveField((along * endWorld) + (crossTerm * line.OffsetWorld), scale));
#line 271 "wave_fraunhofer_diffraction.lusl"
        float2 weight = float2(arc.y, -arc.x) * ((0.5f * heightSign) / (2.0f * PI));
        return MultiplyWaveField(weight, MultiplyWaveField(wave, MakeWavePhase(middle.y)));
    }
    return MultiplyWaveField(wave, MakeWavePhase(middle.y)) * (angle / (2.0f * PI));
}
#line 278 "wave_fraunhofer_diffraction.lusl"
WaveEdgeSide ClassifyFraunhoferSegment(SceneContext scene, WaveEdgeConnection connection, WaveInteractionRegion region, FraunhoferLine line, uint faceTriangles[2], uint faceBegins[2], uint faceEnds[2], WaveEdgeSide faceSides[2], uint faceCount, float beginWorld, float endWorld)
{
#line 290 "wave_fraunhofer_diffraction.lusl"
    float middleWorld = (beginWorld + endWorld) * 0.5f;
    float edgeCoordinate = (middleWorld - line.BeginAlongWorld) / (line.EndAlongWorld - line.BeginAlongWorld);
    bool isLeftOwned = false;
    bool isRightOwned = false;
    for (uint face = 0u; face < faceCount; face++)
    {
        if (faceSides[face] == WaveEdgeSide::None)
        {
#line 297 "wave_fraunhofer_diffraction.lusl"
            continue;
        }
#line 298 "wave_fraunhofer_diffraction.lusl"
        float3 weights = float3(0.0f);
        weights[faceBegins[face]] = 1.0f - edgeCoordinate;
        weights[faceEnds[face]] = edgeCoordinate;
        if (IsWaveTriangleCovered(scene, faceTriangles[face], weights.yz) == false)
        {
#line 302 "wave_fraunhofer_diffraction.lusl"
            continue;
        }
#line 303 "wave_fraunhofer_diffraction.lusl"
        if (faceSides[face] == WaveEdgeSide::ObstacleLeft)
        {
#line 304 "wave_fraunhofer_diffraction.lusl"
            isLeftOwned = true;
        }
        else
        {
#line 306 "wave_fraunhofer_diffraction.lusl"
            isRightOwned = true;
        }
    }
#line 308 "wave_fraunhofer_diffraction.lusl"
    if (isLeftOwned == isRightOwned)
    {
#line 309 "wave_fraunhofer_diffraction.lusl"
        return WaveEdgeSide::None;
    }
#line 310 "wave_fraunhofer_diffraction.lusl"
    float offsetWorld = max(0.015625f * (endWorld - beginWorld), connection.RoundoffWorld);
    float openSign = (isLeftOwned == true) ? (-1.0f) : 1.0f;
    float2 normal = float2(-line.TangentFrustum.y, line.TangentFrustum.x);
    float2 samplePlaneWorld = (normal * (line.OffsetWorld + (openSign * offsetWorld))) + (line.TangentFrustum * middleWorld);
    if (IsWavePointBlocked(scene, region, samplePlaneWorld) == true)
    {
#line 315 "wave_fraunhofer_diffraction.lusl"
        return WaveEdgeSide::None;
    }
#line 316 "wave_fraunhofer_diffraction.lusl"
    return (isLeftOwned == true) ? WaveEdgeSide::ObstacleLeft : WaveEdgeSide::ObstacleRight;
}
#line 319 "wave_fraunhofer_diffraction.lusl"
WaveQuery AddFraunhoferRegionFields(SceneContext scene, WaveEdgeConnection connection, WaveInteractionRegion region, inout float2 inoutField)
{
#line 324 "wave_fraunhofer_diffraction.lusl"
    float3 axisYWorld = cross(connection.DirectionWorld, connection.AxisXWorld);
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
#line 334 "wave_fraunhofer_diffraction.lusl"
                continue;
            }
#line 335 "wave_fraunhofer_diffraction.lusl"
            uint faceTriangles[2] = LudusWaveFraunhoferDiffractionZero0();
            faceTriangles[0u] = region.Triangles[slot];
            faceTriangles[1u] = WAVE_UTD_NO_TRIANGLE;
            uint faceBegins[2] = LudusWaveFraunhoferDiffractionZero0();
            faceBegins[0u] = corner;
            uint faceEnds[2] = LudusWaveFraunhoferDiffractionZero0();
            faceEnds[0u] = endCorner;
            WaveEdgeSide faceSides[2] = LudusWaveFraunhoferDiffractionZero1();
            faceSides[0u] = WaveEdgeSide::None;
            faceSides[1u] = WaveEdgeSide::None;
            uint faceCount = 1u;
            bool isVisitedElsewhere = false;
            for (uint other = 0u; other < region.TriangleCount; other++)
            {
                if (other == slot)
                {
#line 350 "wave_fraunhofer_diffraction.lusl"
                    continue;
                }
#line 351 "wave_fraunhofer_diffraction.lusl"
                TriangleData candidate = GetTriangle(scene, region.Triangles[other]);
                uint candidateBegin = FindUtdCorner(candidate, beginWorld);
                uint candidateEnd = FindUtdCorner(candidate, endWorld);
                if ((candidateBegin == WAVE_UTD_NO_CORNER) || (candidateEnd == WAVE_UTD_NO_CORNER))
                {
#line 355 "wave_fraunhofer_diffraction.lusl"
                    continue;
                }
#line 356 "wave_fraunhofer_diffraction.lusl"
                if ((other < slot) || (faceCount == WAVE_FRAUNHOFER_DIFFRACTION_EDGE_FACES))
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
#line 367 "wave_fraunhofer_diffraction.lusl"
                continue;
            }
#line 368 "wave_fraunhofer_diffraction.lusl"
            if (faceCount == 1u)
            {
#line 372 "wave_fraunhofer_diffraction.lusl"
                uint outsideTriangle;
                uint outsideBegin;
                uint outsideEnd;
                uint outsideCount;
                WaveQuery searched = FindWaveEdgeFacesOutsideRegion(scene, region, beginWorld, endWorld, outsideTriangle, outsideBegin, outsideEnd, outsideCount);
#line 384 "wave_fraunhofer_diffraction.lusl"
                if (searched != WaveQuery::Ready)
                {
#line 385 "wave_fraunhofer_diffraction.lusl"
                    return searched;
                }
                if (outsideCount == WAVE_FRAUNHOFER_DIFFRACTION_EDGE_FACES)
                {
#line 388 "wave_fraunhofer_diffraction.lusl"
                    continue;
                }
#line 389 "wave_fraunhofer_diffraction.lusl"
                if (outsideCount == 1u)
                {
                    faceTriangles[faceCount] = outsideTriangle;
                    faceBegins[faceCount] = outsideBegin;
                    faceEnds[faceCount] = outsideEnd;
                    faceCount++;
                }
            }
            float3 beginOffsetWorld = beginWorld - connection.SourceWorld;
            float3 endOffsetWorld = endWorld - connection.SourceWorld;
            float beginDepthWorld = dot(beginOffsetWorld, connection.DirectionWorld);
            float endDepthWorld = dot(endOffsetWorld, connection.DirectionWorld);
            if ((((beginDepthWorld <= 0.0f) || (beginDepthWorld >= connection.DistanceWorld)) || (endDepthWorld <= 0.0f)) || (endDepthWorld >= connection.DistanceWorld))
            {
                continue;
            }
#line 404 "wave_fraunhofer_diffraction.lusl"
            float2 beginPlaneWorld = float2(dot(beginOffsetWorld, connection.AxisXWorld), dot(beginOffsetWorld, axisYWorld));
#line 406 "wave_fraunhofer_diffraction.lusl"
            float2 endPlaneWorld = float2(dot(endOffsetWorld, connection.AxisXWorld), dot(endOffsetWorld, axisYWorld));
            float2 deltaPlaneWorld = endPlaneWorld - beginPlaneWorld;
            float lengthWorld = length(deltaPlaneWorld);
            if ((lengthWorld <= 0.0f) || (IsFiniteBits(lengthWorld) == false))
            {
#line 410 "wave_fraunhofer_diffraction.lusl"
                continue;
            }
#line 411 "wave_fraunhofer_diffraction.lusl"
            FraunhoferLine line;
            line.TangentFrustum = deltaPlaneWorld / lengthWorld;
            line.OffsetWorld = (beginPlaneWorld.y * line.TangentFrustum.x) - (beginPlaneWorld.x * line.TangentFrustum.y);
            line.BeginAlongWorld = dot(beginPlaneWorld, line.TangentFrustum);
            line.EndAlongWorld = line.BeginAlongWorld + lengthWorld;
            line.BeginDepthWorld = beginDepthWorld;
            line.EndDepthWorld = endDepthWorld;
            float2 normal = float2(-line.TangentFrustum.y, line.TangentFrustum.x);
            for (uint face = 0u; face < faceCount; face++)
            {
                TriangleData owner = GetTriangle(scene, faceTriangles[face]);
                uint third = (WAVE_UTD_CORNER_INDEX_SUM - faceBegins[face]) - faceEnds[face];
                float3 thirdOffsetWorld = GetUtdCorner(owner, third) - connection.SourceWorld;
                float2 thirdPlaneWorld = float2(dot(thirdOffsetWorld, connection.AxisXWorld), dot(thirdOffsetWorld, axisYWorld));
#line 426 "wave_fraunhofer_diffraction.lusl"
                float side = dot(thirdPlaneWorld - beginPlaneWorld, normal);
                faceSides[face] = (side > 0.0f) ? WaveEdgeSide::ObstacleLeft : ((side < 0.0f) ? WaveEdgeSide::ObstacleRight : WaveEdgeSide::None);
            }
#line 431 "wave_fraunhofer_diffraction.lusl"
            float envelopeRadiusWorld = connection.EnvelopeRadiusWorld + (connection.EnvelopeSlope * max(line.BeginDepthWorld, line.EndDepthWorld));
#line 433 "wave_fraunhofer_diffraction.lusl"
            bool isAstigmatic = connection.Astigmatism.IsAstigmatic;
            float lowWorld = line.BeginAlongWorld;
            float highWorld = line.EndAlongWorld;
            if (isAstigmatic == true)
            {
#line 439 "wave_fraunhofer_diffraction.lusl"
                float2 major = float2(dot(connection.EnvelopeAxisXWorld, connection.AxisXWorld), dot(connection.EnvelopeAxisXWorld, axisYWorld));
#line 441 "wave_fraunhofer_diffraction.lusl"
                float2 whiten = float2(1.0f, 1.0f / connection.EnvelopeMinorToMajor) / envelopeRadiusWorld;
                float2 origin = float2(dot(normal, major), (normal.y * major.x) - (normal.x * major.y)) * (whiten * line.OffsetWorld);
#line 444 "wave_fraunhofer_diffraction.lusl"
                float2 change = float2(dot(line.TangentFrustum, major), (line.TangentFrustum.y * major.x) - (line.TangentFrustum.x * major.y)) * whiten;
#line 447 "wave_fraunhofer_diffraction.lusl"
                float quadratic = dot(change, change);
                float linear = dot(origin, change);
                float discriminant = (linear * linear) - (quadratic * (dot(origin, origin) - 1.0f));
                if ((discriminant <= 0.0f) || (quadratic <= 0.0f))
                {
#line 451 "wave_fraunhofer_diffraction.lusl"
                    continue;
                }
#line 452 "wave_fraunhofer_diffraction.lusl"
                float root = sqrt(discriminant);
                lowWorld = max(lowWorld, ((-linear) - root) / quadratic);
                highWorld = min(highWorld, ((-linear) + root) / quadratic);
            }
            else
            {
                float chordSquaredWorld = (envelopeRadiusWorld * envelopeRadiusWorld) - (line.OffsetWorld * line.OffsetWorld);
#line 460 "wave_fraunhofer_diffraction.lusl"
                if (chordSquaredWorld <= 0.0f)
                {
#line 461 "wave_fraunhofer_diffraction.lusl"
                    continue;
                }
#line 462 "wave_fraunhofer_diffraction.lusl"
                float chordWorld = sqrt(chordSquaredWorld);
                lowWorld = max(line.BeginAlongWorld, -chordWorld);
                highWorld = min(line.EndAlongWorld, chordWorld);
            }
            if (lowWorld >= highWorld)
            {
#line 467 "wave_fraunhofer_diffraction.lusl"
                continue;
            }
#line 468 "wave_fraunhofer_diffraction.lusl"
            float magnitude = 0.0f;
#line 470 "wave_fraunhofer_diffraction.lusl"
            float stationaryWorld = 0.0f;
            if (isAstigmatic == true)
            {
                WaveComplexSymmetric firstKernel = EvaluateAstigmaticFraunhoferKernel(connection, line.BeginDepthWorld);
                WaveComplexSymmetric lastKernel = EvaluateAstigmaticFraunhoferKernel(connection, line.EndDepthWorld);
#line 476 "wave_fraunhofer_diffraction.lusl"
                magnitude = max(max(length(firstKernel.XX), length(firstKernel.YY)) + length(firstKernel.XY), max(length(lastKernel.XX), length(lastKernel.YY)) + length(lastKernel.XY));
#line 478 "wave_fraunhofer_diffraction.lusl"
                WaveComplexSymmetric middleKernel = EvaluateAstigmaticFraunhoferKernel(connection, (line.BeginDepthWorld + line.EndDepthWorld) * 0.5f);
#line 480 "wave_fraunhofer_diffraction.lusl"
                float alongCurvature = EvaluateWaveComplexQuadratic(middleKernel, line.TangentFrustum).y;
                if (alongCurvature != 0.0f)
                {
#line 482 "wave_fraunhofer_diffraction.lusl"
                    stationaryWorld = ((-line.OffsetWorld) * EvaluateWaveComplexCross(middleKernel, line.TangentFrustum).y) / alongCurvature;
                }
            }
            else
            {
                float2 firstKernel = EvaluateFraunhoferKernel(connection, line.BeginDepthWorld);
                float2 lastKernel = EvaluateFraunhoferKernel(connection, line.EndDepthWorld);
                magnitude = max(length(firstKernel), length(lastKernel));
            }
            float shortestWorld = 0.2f / sqrt(magnitude);
            float startWorld = min(max(stationaryWorld, lowWorld), highWorld);
            float2 edgeField = float2(0.0f);
            bool hasBoundary = false;
            for (uint direction = 0u; direction < WAVE_FRAUNHOFER_WALK_DIRECTIONS; direction++)
            {
                float walkSign = (direction == 0u) ? 1.0f : (-1.0f);
                float alongWorld = startWorld;
                uint segment = 0u;
                while (((walkSign > 0.0f) ? (alongWorld < highWorld) : (alongWorld > lowWorld)) == true)
                {
                    if (segment == 160u)
                    {
#line 503 "wave_fraunhofer_diffraction.lusl"
                        return WaveQuery::PropagationCapacity;
                    }
#line 504 "wave_fraunhofer_diffraction.lusl"
                    segment++;
                    float stepWorld = max(shortestWorld, 0.1f * abs(alongWorld - stationaryWorld));
#line 507 "wave_fraunhofer_diffraction.lusl"
                    float nextWorld = (walkSign > 0.0f) ? min(highWorld, alongWorld + stepWorld) : max(lowWorld, alongWorld - stepWorld);
#line 509 "wave_fraunhofer_diffraction.lusl"
                    float spanBeginWorld = min(alongWorld, nextWorld);
                    float spanEndWorld = max(alongWorld, nextWorld);
                    alongWorld = nextWorld;
                    WaveEdgeSide side = ClassifyFraunhoferSegment(scene, connection, region, line, faceTriangles, faceBegins, faceEnds, faceSides, faceCount, spanBeginWorld, spanEndWorld);
#line 523 "wave_fraunhofer_diffraction.lusl"
                    if (side == WaveEdgeSide::None)
                    {
#line 524 "wave_fraunhofer_diffraction.lusl"
                        continue;
                    }
#line 525 "wave_fraunhofer_diffraction.lusl"
                    edgeField += EvaluateFraunhoferSegment(connection, line, side, spanBeginWorld, spanEndWorld);
                    hasBoundary = true;
                }
            }
            if (hasBoundary == false)
            {
#line 530 "wave_fraunhofer_diffraction.lusl"
                continue;
            }
#line 531 "wave_fraunhofer_diffraction.lusl"
            if ((IsFiniteBits(edgeField.x) == false) || (IsFiniteBits(edgeField.y) == false))
            {
#line 532 "wave_fraunhofer_diffraction.lusl"
                return WaveQuery::Invalid;
            }
#line 533 "wave_fraunhofer_diffraction.lusl"
            float stationaryCoordinate = (startWorld - line.BeginAlongWorld) / lengthWorld;
            float3 pointWorld = beginWorld + ((endWorld - beginWorld) * stationaryCoordinate);
            float pointDepthWorld = beginDepthWorld + ((endDepthWorld - beginDepthWorld) * stationaryCoordinate);
            uint2 excluded = uint2(faceTriangles[0u], faceTriangles[1u]);
#line 538 "wave_fraunhofer_diffraction.lusl"
            float3 incidentOriginWorld = GetWaveIncidentOriginWorld(connection, pointWorld);
            float incidentLengthWorld = length(pointWorld - incidentOriginWorld);
            float incidentFraction = min(1.0f, region.Frustum.NearWorld / pointDepthWorld);
#line 542 "wave_fraunhofer_diffraction.lusl"
            float incidentNearWorld = (connection.LegBeginWorld > 0.0f) ? (connection.EndpointEscapeWorld + ((connection.LegBeginWorld * incidentLengthWorld) / pointDepthWorld)) : connection.EndpointEscapeWorld;
#line 546 "wave_fraunhofer_diffraction.lusl"
            bool isIncidentClear;
            WaveQuery status = IsWaveSegmentClear(scene, incidentOriginWorld, pointWorld, incidentNearWorld, incidentLengthWorld * (1.0f - incidentFraction), excluded, isIncidentClear);
#line 554 "wave_fraunhofer_diffraction.lusl"
            if (status != WaveQuery::Ready)
            {
#line 555 "wave_fraunhofer_diffraction.lusl"
                return status;
            }
#line 556 "wave_fraunhofer_diffraction.lusl"
            if (isIncidentClear == false)
            {
#line 557 "wave_fraunhofer_diffraction.lusl"
                continue;
            }
#line 558 "wave_fraunhofer_diffraction.lusl"
            float diffractedLengthWorld = length(connection.ReceiverWorld - pointWorld);
            float diffractedFraction = max(0.0f, (region.Frustum.FarWorld - pointDepthWorld) / (connection.DistanceWorld - pointDepthWorld));
#line 561 "wave_fraunhofer_diffraction.lusl"
            float beyondLegWorld = connection.DistanceWorld - connection.LegEndWorld;
            float diffractedMarginWorld = (beyondLegWorld > 0.0f) ? (connection.EndpointEscapeWorld + ((beyondLegWorld * diffractedLengthWorld) / (connection.DistanceWorld - pointDepthWorld))) : connection.EndpointEscapeWorld;
#line 566 "wave_fraunhofer_diffraction.lusl"
            bool isDiffractedClear;
            status = IsWaveSegmentClear(scene, pointWorld, connection.ReceiverWorld, diffractedLengthWorld * diffractedFraction, diffractedMarginWorld, excluded, isDiffractedClear);
#line 574 "wave_fraunhofer_diffraction.lusl"
            if (status != WaveQuery::Ready)
            {
#line 575 "wave_fraunhofer_diffraction.lusl"
                return status;
            }
#line 576 "wave_fraunhofer_diffraction.lusl"
            if (isDiffractedClear == true)
            {
#line 577 "wave_fraunhofer_diffraction.lusl"
                inoutField += edgeField;
            }
        }
    }
#line 580 "wave_fraunhofer_diffraction.lusl"
    return WaveQuery::Ready;
}
// clang-format on
