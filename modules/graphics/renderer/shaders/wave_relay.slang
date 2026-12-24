// Generated from wave_relay.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU edge connections and specular relays; included by wave_fraunhofer_diffraction.slang. See
// EvaluateWaveEdgeChain in wave_edge_diffraction.cpp and the relay functions in wave_connection.cpp for the
// declared fields and limits, and reference_path.cpp for attribution (Steinberg and Pharr 2026, Sections 3, 4.2
// and 5.2). Leg walks, edge fields, relay bookkeeping and coherent accumulation execute here on the GPU.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
typealias LudusWaveRelayArray143 = uint[256];
typealias LudusWaveRelayArray154 = float3[9];
typealias LudusWaveRelayArray155 = float[9];
WaveJonesAnisotropy LudusWaveRelayZero0()
{
    WaveJonesAnisotropy value;
    value.Linear = float2(0.0f);
    value.Diagonal = float2(0.0f);
    value.Rotation = float2(0.0f);
    return value;
}
WaveLegAstigmatism LudusWaveRelayZero1()
{
    WaveLegAstigmatism value;
    value.SourceWorld = float3(0.0f);
    value.ReceiverWorld = float3(0.0f);
    value.IsAstigmatic = false;
    return value;
}
WaveEdgeConnection LudusWaveRelayZero2()
{
    WaveEdgeConnection value;
    value.SourceWorld = float3(0.0f);
    value.ReceiverWorld = float3(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.AxisXWorld = float3(0.0f);
    value.FrameHandedness = 0.0f;
    value.DistanceWorld = 0.0f;
    value.WavelengthWorld = 0.0f;
    value.SigmaWorldSquared = 0.0f;
    value.EnvelopeRadiusWorld = 0.0f;
    value.EnvelopeSlope = 0.0f;
    value.EndpointEscapeWorld = 0.0f;
    value.RoundoffWorld = 0.0f;
    value.IsBallisticBlocked = false;
    value.LegBeginWorld = 0.0f;
    value.LegEndWorld = 0.0f;
    value.WaistDepthWorld = 0.0f;
    value.IsDistantSource = false;
    value.Astigmatism = LudusWaveRelayZero1();
    value.EnvelopeMinorToMajor = 0.0f;
    value.EnvelopeAxisXWorld = float3(0.0f);
    return value;
}
EllipticalCone LudusWaveRelayZero3()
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
LudusWaveRelayArray143 LudusWaveRelayZero4()
{
    LudusWaveRelayArray143 value;
    for (uint i = 0u; i < 256u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
WaveInteractionRegion LudusWaveRelayZero5()
{
    WaveInteractionRegion value;
    value.Frustum = LudusWaveRelayZero3();
    value.Triangles = LudusWaveRelayZero4();
    value.TriangleCount = 0u;
    return value;
}
LudusWaveRelayArray154 LudusWaveRelayZero6()
{
    LudusWaveRelayArray154 value;
    for (uint i = 0u; i < 9u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
LudusWaveRelayArray155 LudusWaveRelayZero7()
{
    LudusWaveRelayArray155 value;
    for (uint i = 0u; i < 9u; ++i)
    {
        value[i] = 0.0f;
    }
    return value;
}
WaveRelay LudusWaveRelayZero8()
{
    WaveRelay value;
    value.OriginsWorld = LudusWaveRelayZero6();
    value.RefractiveIndices = LudusWaveRelayZero7();
    value.ReflectionMask = 0u;
    value.SegmentCount = 0u;
    value.HasConflict = false;
    return value;
}
WaveConnectionChain LudusWaveRelayZero9()
{
    WaveConnectionChain value;
    value.BeginWorld = LudusWaveRelayZero6();
    value.EndWorld = LudusWaveRelayZero6();
    value.DirectionWorld = LudusWaveRelayZero6();
    value.LengthWorld = LudusWaveRelayZero7();
    value.RefractiveIndex = LudusWaveRelayZero7();
    value.ReflectedEntryMask = 0u;
    value.LegCount = 0u;
    value.IsDistantSource = false;
    return value;
}
#line 4 "wave_relay.lusl"
static const uint WAVE_RELAY_WAVE_CONNECTION_LEGS = 9u;
static const uint WAVE_RELAY_WAVE_REGION_TRIANGLES = 256u;
static const uint WAVE_RELAY_WAVE_SAMPLING_TERMS = 8u;
static const uint WAVE_RELAY_WAVE_UTD_CHAIN_CANDIDATES = 8u;
#line 163 "wave_relay.lusl"
enum class WaveConnectionOperator : uint
{
    AngularSpectrum = 0u,
    UtdEdgeDiffraction = 1u,
    FraunhoferEdgeDiffraction = 2u,
    UtdMultipleEdgeDiffraction = 3u,
};
#line 179 "wave_relay.lusl"
[noinline]
WaveQuery EvaluateWaveEdgeBoundaryChain(SceneContext scene, WaveConnectionChain chain, float wavelengthWorld, WaveConnectionOperator connectionOperator, bool isRecordingTerms, inout WaveSamplingTerms inoutTerms, bool isConducting, inout WaveJonesAnisotropy inoutAnisotropy, inout float2 inoutField)
{
#line 189 "wave_relay.lusl"
    bool isEdgeConducting = ((isConducting == true) && (connectionOperator != WaveConnectionOperator::FraunhoferEdgeDiffraction)) && (isRecordingTerms == false);
#line 192 "wave_relay.lusl"
    WaveJonesAnisotropy pathAnisotropy = LudusWaveRelayZero0();
    float distanceWorld;
    float endpointEscapeWorld;
    float roundoffWorld;
    WaveQuery status = MeasureWaveConnectionChain(chain, wavelengthWorld, distanceWorld, endpointEscapeWorld, roundoffWorld);
#line 198 "wave_relay.lusl"
    if (status != WaveQuery::Ready)
    {
#line 199 "wave_relay.lusl"
        return status;
    }
#line 200 "wave_relay.lusl"
    float wavenumber = (2.0f * PI) / wavelengthWorld;
    float sigmaWorldSquared = distanceWorld / wavenumber;
#line 203 "wave_relay.lusl"
    WaveEnvelope envelope = MakeWaveEnvelope(sigmaWorldSquared, distanceWorld, chain.IsDistantSource);
#line 205 "wave_relay.lusl"
    WaveAstigmatism total = MeasureWaveAstigmatism(chain);
    WaveAstigmatism walker = MakeStigmaticWaveAstigmatism();
    float3 axisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0u]);
    float handedness = 1.0f;
#line 211 "wave_relay.lusl"
    float ballisticProduct = 1.0f;
    float2 diffracted = float2(0.0f);
    float legStartWorld = 0.0f;
    uint interaction = 0u;
    for (uint leg = 0u; leg < chain.LegCount; leg++)
    {
        if (leg > 0u)
        {
#line 218 "wave_relay.lusl"
            EnterWaveAstigmaticLeg(chain, leg, axisXWorld, handedness, walker);
        }
#line 219 "wave_relay.lusl"
        if ((leg > 0u) && (TryCarryWaveConnectionFrame(chain.DirectionWorld[leg - 1u], chain.DirectionWorld[leg], (chain.ReflectedEntryMask & (1u << (leg & 31u))) != 0u, axisXWorld, handedness) == false))
        {
#line 224 "wave_relay.lusl"
            return WaveQuery::Invalid;
        }
#line 225 "wave_relay.lusl"
        float refractiveIndex = chain.RefractiveIndex[leg];
        float legLengthWorld = chain.LengthWorld[leg];
        float3 beginWorld = chain.BeginWorld[leg];
        float3 directionWorld = chain.DirectionWorld[leg];
        float legStartReducedWorld = legStartWorld;
        legStartWorld += legLengthWorld / refractiveIndex;
        WaveAstigmatism legStart = walker;
        AdvanceWaveAstigmatism(legLengthWorld / refractiveIndex, walker);
#line 234 "wave_relay.lusl"
        if ((2.0f * endpointEscapeWorld) >= legLengthWorld)
        {
#line 235 "wave_relay.lusl"
            continue;
        }
#line 236 "wave_relay.lusl"
        bool isAstigmatic = total.IsAstigmatic;
        float2 depthsReducedWorld = float2(legStartReducedWorld, distanceWorld);
        WaveLegAstigmatism astigmatism = MakeWaveLegAstigmatism(legStart, total, refractiveIndex, handedness, depthsReducedWorld);
#line 240 "wave_relay.lusl"
        EllipticalCone cone = (isAstigmatic == true) ? MakeWaveAstigmaticLegEnvelopeCone(chain, leg, axisXWorld, astigmatism, depthsReducedWorld, wavenumber) : MakeWaveLegEnvelopeCone(envelope, chain, leg, axisXWorld, legStartReducedWorld);
#line 244 "wave_relay.lusl"
        cone.NearWorld = endpointEscapeWorld;
        cone.FarWorld = legLengthWorld - endpointEscapeWorld;
        bool isBlocked;
        status = TraceWaveBallistic(scene, cone, uint2(WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE), isBlocked);
        if (status != WaveQuery::Ready)
        {
#line 249 "wave_relay.lusl"
            return status;
        }
#line 250 "wave_relay.lusl"
        float legBallistic = (isBlocked == true) ? 0.0f : 1.0f;
#line 252 "wave_relay.lusl"
        float2 legField = float2((chain.LegCount == 1u) ? legBallistic : 0.0f, 0.0f);
        WaveJonesAnisotropy legAnisotropy = LudusWaveRelayZero0();
        bool isRecordingLeg = (isRecordingTerms == true) && (chain.LegCount == 1u);
        if (isRecordingLeg == true)
        {
#line 256 "wave_relay.lusl"
            AddWaveSamplingTerm(inoutTerms, legField, chain.EndWorld[leg]);
        }
        float legOffsetWorld = refractiveIndex * legStartReducedWorld;
        float remainingWorld = refractiveIndex * max(0.0f, distanceWorld - legStartWorld);
        WaveEdgeConnection connection = LudusWaveRelayZero2();
        connection.SourceWorld = beginWorld - (directionWorld * legOffsetWorld);
        connection.ReceiverWorld = chain.EndWorld[leg] + (directionWorld * remainingWorld);
        connection.DirectionWorld = directionWorld;
        connection.AxisXWorld = axisXWorld;
        connection.FrameHandedness = handedness;
        connection.DistanceWorld = refractiveIndex * distanceWorld;
        connection.WavelengthWorld = wavelengthWorld / refractiveIndex;
        connection.SigmaWorldSquared = sigmaWorldSquared;
#line 270 "wave_relay.lusl"
        connection.EnvelopeRadiusWorld = (isAstigmatic == true) ? (cone.RadiusWorld - (cone.Slope * legOffsetWorld)) : envelope.SourceRadiusWorld;
#line 273 "wave_relay.lusl"
        connection.EnvelopeSlope = (isAstigmatic == true) ? cone.Slope : (envelope.Slope / refractiveIndex);
        connection.Astigmatism = astigmatism;
        connection.EnvelopeMinorToMajor = cone.MinorToMajor;
        connection.EnvelopeAxisXWorld = cone.AxisXWorld;
        connection.EndpointEscapeWorld = endpointEscapeWorld;
        connection.RoundoffWorld = roundoffWorld;
        connection.IsBallisticBlocked = isBlocked;
        connection.LegBeginWorld = legOffsetWorld;
        connection.LegEndWorld = legOffsetWorld + legLengthWorld;
#line 283 "wave_relay.lusl"
        connection.WaistDepthWorld = (chain.IsDistantSource == true) ? (refractiveIndex * distanceWorld) : 0.0f;
        connection.IsDistantSource = chain.IsDistantSource;
#line 286 "wave_relay.lusl"
        float sourceEscapeWorld;
        bool isEscapeBlocked;
        bool isEntirelyBallistic;
        status = EscapeWaveOrigin(scene, cone, wavelengthWorld, false, sourceEscapeWorld, isEscapeBlocked, isEntirelyBallistic);
#line 296 "wave_relay.lusl"
        if (status != WaveQuery::Ready)
        {
#line 297 "wave_relay.lusl"
            return status;
        }
#line 298 "wave_relay.lusl"
        bool hasRegions = isEntirelyBallistic == false;
        float receiverEscapeWorld = 0.0f;
        if (hasRegions == true)
        {
#line 303 "wave_relay.lusl"
            EllipticalCone reverse = cone;
            reverse.OriginWorld = chain.EndWorld[leg];
            reverse.DirectionWorld = -directionWorld;
            reverse.RadiusWorld = cone.RadiusWorld + (cone.Slope * legLengthWorld);
            reverse.Slope = 0.0f;
            status = EscapeWaveOrigin(scene, reverse, wavelengthWorld, false, receiverEscapeWorld, isEscapeBlocked, isEntirelyBallistic);
#line 315 "wave_relay.lusl"
            if (status != WaveQuery::Ready)
            {
#line 316 "wave_relay.lusl"
                return status;
            }
#line 317 "wave_relay.lusl"
            hasRegions = isEntirelyBallistic == false;
        }
        if (hasRegions == true)
        {
            cone.NearWorld = sourceEscapeWorld;
            cone.FarWorld = max(cone.NearWorld, legLengthWorld - receiverEscapeWorld);
            bool isLegComplete = false;
#line 325 "wave_relay.lusl"
            bool isMultipleEdge = (connectionOperator == WaveConnectionOperator::UtdMultipleEdgeDiffraction) && (isRecordingLeg == false);
#line 327 "wave_relay.lusl"
            UtdChainCandidates candidates;
            candidates.Count = 0u;
            candidates.CurrentRegion = 0u;
            candidates.RegionCount = 0u;
            candidates.LastRegion = 0u;
            for (; interaction < 64u; interaction++)
            {
                if (cone.NearWorld >= cone.FarWorld)
                {
                    isLegComplete = true;
                    break;
                }
                WaveInteractionRegion region = LudusWaveRelayZero5();
                status = FindWaveInteractionRegion(scene, cone, region);
                if (status != WaveQuery::Ready)
                {
#line 342 "wave_relay.lusl"
                    return status;
                }
#line 343 "wave_relay.lusl"
                if (region.TriangleCount == 0u)
                {
                    isLegComplete = true;
                    break;
                }
#line 349 "wave_relay.lusl"
                WaveInteractionRegion virtualRegion = region;
                virtualRegion.Frustum.OriginWorld = connection.SourceWorld;
#line 352 "wave_relay.lusl"
                virtualRegion.Frustum.AxisXWorld = axisXWorld;
                virtualRegion.Frustum.NearWorld = region.Frustum.NearWorld + legOffsetWorld;
                virtualRegion.Frustum.FarWorld = region.Frustum.FarWorld + legOffsetWorld;
                if ((connectionOperator == WaveConnectionOperator::FraunhoferEdgeDiffraction) && (isRecordingLeg == false))
                {
#line 356 "wave_relay.lusl"
                    status = AddFraunhoferRegionFields(scene, connection, virtualRegion, legField);
                }
                else
                {
#line 358 "wave_relay.lusl"
                    status = AddUtdRegionEdgeFields(scene, connection, virtualRegion, isMultipleEdge, candidates, isRecordingLeg, inoutTerms, legField, isEdgeConducting, legAnisotropy);
                }
#line 368 "wave_relay.lusl"
                if (status != WaveQuery::Ready)
                {
#line 369 "wave_relay.lusl"
                    return status;
                }
#line 370 "wave_relay.lusl"
                candidates.CurrentRegion++;
                float nextNearWorld = asfloat(asuint(region.Frustum.FarWorld) + 1u);
                cone.NearWorld = min(cone.FarWorld, nextNearWorld);
                if ((cone.FarWorld - cone.NearWorld) > (2.0f * wavelengthWorld))
                {
#line 376 "wave_relay.lusl"
                    EllipticalCone skip = cone;
                    skip.OriginWorld = beginWorld + (directionWorld * cone.NearWorld);
                    skip.RadiusWorld = cone.RadiusWorld + (cone.Slope * cone.NearWorld);
                    skip.FarWorld = cone.FarWorld - cone.NearWorld;
                    skip.NearWorld = min(skip.FarWorld, endpointEscapeWorld);
                    float skippedWorld;
                    status = EscapeWaveOrigin(scene, skip, wavelengthWorld, false, skippedWorld, isEscapeBlocked, isEntirelyBallistic);
#line 389 "wave_relay.lusl"
                    if (status != WaveQuery::Ready)
                    {
#line 390 "wave_relay.lusl"
                        return status;
                    }
#line 391 "wave_relay.lusl"
                    cone.NearWorld = (isEntirelyBallistic == true) ? cone.FarWorld : min(cone.FarWorld, cone.NearWorld + skippedWorld);
                }
            }
#line 395 "wave_relay.lusl"
            if (isLegComplete == false)
            {
#line 396 "wave_relay.lusl"
                return WaveQuery::PropagationCapacity;
            }
#line 397 "wave_relay.lusl"
            interaction++;
            if (isMultipleEdge == true)
            {
                status = AddUtdChainFields(scene, connection, candidates, legField, isEdgeConducting, legAnisotropy);
                if (status != WaveQuery::Ready)
                {
#line 402 "wave_relay.lusl"
                    return status;
                }
            }
        }
#line 405 "wave_relay.lusl"
        if (chain.LegCount == 1u)
        {
            inoutField = legField;
            if (isEdgeConducting == true)
            {
#line 409 "wave_relay.lusl"
                inoutAnisotropy = legAnisotropy;
            }
#line 410 "wave_relay.lusl"
            return WaveQuery::Ready;
        }
        diffracted = (diffracted * legBallistic) + (legField * ballisticProduct);
        if (isEdgeConducting == true)
        {
#line 416 "wave_relay.lusl"
            pathAnisotropy.Linear = (pathAnisotropy.Linear * legBallistic) + (legAnisotropy.Linear * ballisticProduct);
            pathAnisotropy.Diagonal = (pathAnisotropy.Diagonal * legBallistic) + (legAnisotropy.Diagonal * ballisticProduct);
            pathAnisotropy.Rotation = (pathAnisotropy.Rotation * legBallistic) + (legAnisotropy.Rotation * ballisticProduct);
        }
        ballisticProduct *= legBallistic;
    }
    inoutField = float2(ballisticProduct + diffracted.x, diffracted.y);
    if (isEdgeConducting == true)
    {
#line 424 "wave_relay.lusl"
        inoutAnisotropy = pathAnisotropy;
    }
#line 425 "wave_relay.lusl"
    return WaveQuery::Ready;
}
#line 428 "wave_relay.lusl"
WaveQuery EvaluateWaveEdgeChain(SceneContext scene, WaveConnectionChain chain, float wavelengthWorld, WaveConnectionOperator connectionOperator, bool isRecordingTerms, inout WaveSamplingTerms inoutTerms, inout float2 inoutField)
{
#line 436 "wave_relay.lusl"
    WaveJonesAnisotropy ignoredAnisotropy = LudusWaveRelayZero0();
    return EvaluateWaveEdgeBoundaryChain(scene, chain, wavelengthWorld, connectionOperator, isRecordingTerms, inoutTerms, false, ignoredAnisotropy, inoutField);
}
#line 449 "wave_relay.lusl"
WaveQuery EvaluateUtdConnectionToReceiver(SceneContext scene, float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld, float wavelengthWorld, inout float2 inoutField)
{
#line 457 "wave_relay.lusl"
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeChain(scene, MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld), wavelengthWorld, WaveConnectionOperator::UtdEdgeDiffraction, false, ignoredTerms, inoutField);
}
#line 469 "wave_relay.lusl"
WaveQuery EvaluateUtdMultipleEdgeConnectionToReceiver(SceneContext scene, float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld, float wavelengthWorld, inout float2 inoutField)
{
#line 477 "wave_relay.lusl"
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeChain(scene, MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld), wavelengthWorld, WaveConnectionOperator::UtdMultipleEdgeDiffraction, false, ignoredTerms, inoutField);
}
#line 489 "wave_relay.lusl"
WaveQuery EvaluateFraunhoferConnectionToReceiver(SceneContext scene, float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld, float wavelengthWorld, inout float2 inoutField)
{
#line 497 "wave_relay.lusl"
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeChain(scene, MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld), wavelengthWorld, WaveConnectionOperator::FraunhoferEdgeDiffraction, false, ignoredTerms, inoutField);
}
#line 508 "wave_relay.lusl"
WaveQuery CollectWaveSamplingTerms(SceneContext scene, float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld, float wavelengthWorld, inout WaveSamplingTerms inoutTerms)
{
#line 516 "wave_relay.lusl"
    WaveSamplingTerms samplingTerms = BeginWaveSamplingTerms();
    float2 field = float2(0.0f);
    WaveQuery status = EvaluateWaveEdgeChain(scene, MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld), wavelengthWorld, WaveConnectionOperator::UtdEdgeDiffraction, true, samplingTerms, field);
#line 526 "wave_relay.lusl"
    if (status == WaveQuery::Ready)
    {
#line 527 "wave_relay.lusl"
        inoutTerms = samplingTerms;
    }
#line 528 "wave_relay.lusl"
    return status;
}
#line 534 "wave_relay.lusl"
WaveSamplingModel MakeWaveLightSamplingModel(SceneContext scene, float3 corner0World, float3 corner1World, float3 corner2World, float3 receiverWorld, float wavelengthWorld)
{
#line 541 "wave_relay.lusl"
    float3 centroidWorld = ((corner0World + corner1World) + corner2World) * WAVE_SAMPLING_CENTROID_WEIGHT;
    float3 offsetWorld = receiverWorld - centroidWorld;
    float distanceWorld = length(offsetWorld);
    if (((distanceWorld > 0.0f) == false) || (IsFiniteBits(distanceWorld) == false))
    {
#line 545 "wave_relay.lusl"
        return MakeClassicalWaveSamplingModel();
    }
#line 546 "wave_relay.lusl"
    WaveSamplingTerms terms = BeginWaveSamplingTerms();
    if (CollectWaveSamplingTerms(scene, centroidWorld, receiverWorld, offsetWorld / distanceWorld, distanceWorld, wavelengthWorld, terms) != WaveQuery::Ready)
    {
#line 554 "wave_relay.lusl"
        return MakeClassicalWaveSamplingModel();
    }
#line 555 "wave_relay.lusl"
    return MakeWaveSamplingModel(terms, corner0World, corner1World, corner2World, wavelengthWorld);
}
#line 559 "wave_relay.lusl"
WaveQuery EvaluateWaveBoundaryChain(SceneContext scene, WaveConnectionChain chain, float wavelengthWorld, WaveConnectionOperator connectionOperator, bool isConducting, inout WaveJonesAnisotropy inoutAnisotropy, inout float2 inoutField)
{
#line 567 "wave_relay.lusl"
    if (connectionOperator == WaveConnectionOperator::AngularSpectrum)
    {
#line 568 "wave_relay.lusl"
        return EvaluateWaveChainConnection(scene, chain, wavelengthWorld, inoutField);
    }
#line 569 "wave_relay.lusl"
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeBoundaryChain(scene, chain, wavelengthWorld, connectionOperator, false, ignoredTerms, isConducting, inoutAnisotropy, inoutField);
}
#line 581 "wave_relay.lusl"
WaveQuery EvaluateWaveChain(SceneContext scene, WaveConnectionChain chain, float wavelengthWorld, WaveConnectionOperator connectionOperator, inout float2 inoutField)
{
#line 587 "wave_relay.lusl"
    WaveJonesAnisotropy ignoredAnisotropy = LudusWaveRelayZero0();
    return EvaluateWaveBoundaryChain(scene, chain, wavelengthWorld, connectionOperator, false, ignoredAnisotropy, inoutField);
}
#line 599 "wave_relay.lusl"
struct WaveRelay
{
#line 602 "wave_relay.lusl"
    float3 OriginsWorld[9];
#line 604 "wave_relay.lusl"
    float RefractiveIndices[9];
#line 606 "wave_relay.lusl"
    uint ReflectionMask;
#line 608 "wave_relay.lusl"
    uint SegmentCount;
#line 610 "wave_relay.lusl"
    bool HasConflict;
};
#line 613 "wave_relay.lusl"
WaveRelay BeginWaveRelay(float3 originWorld)
{
    WaveRelay relay = LudusWaveRelayZero8();
    relay.OriginsWorld[0u] = originWorld;
    relay.SegmentCount = 1u;
    return relay;
}
#line 623 "wave_relay.lusl"
void AppendWaveRelayEvent(inout WaveRelay inoutRelay, bool isSolid, float eta, bool isViewerInside, bool isReflected, float3 nextOriginWorld)
{
#line 630 "wave_relay.lusl"
    if ((inoutRelay.SegmentCount == 0u) || (inoutRelay.SegmentCount >= 9u))
    {
        inoutRelay.HasConflict = true;
        return;
    }
    float incomingIndex = ((isSolid == true) && (isViewerInside == true)) ? eta : 1.0f;
    bool isOutgoingInside = (isReflected == true) ? isViewerInside : (isViewerInside == false);
    float outgoingIndex = ((isSolid == true) && (isOutgoingInside == true)) ? eta : 1.0f;
    uint segment = inoutRelay.SegmentCount - 1u;
    if ((inoutRelay.RefractiveIndices[segment] != 0.0f) && (inoutRelay.RefractiveIndices[segment] != incomingIndex))
    {
#line 640 "wave_relay.lusl"
        inoutRelay.HasConflict = true;
    }
#line 641 "wave_relay.lusl"
    inoutRelay.RefractiveIndices[segment] = incomingIndex;
    if (isReflected == true)
    {
#line 643 "wave_relay.lusl"
        inoutRelay.ReflectionMask |= 1u << (segment & 31u);
    }
#line 644 "wave_relay.lusl"
    inoutRelay.OriginsWorld[segment + 1u] = nextOriginWorld;
    inoutRelay.RefractiveIndices[segment + 1u] = outgoingIndex;
    inoutRelay.SegmentCount = segment + 2u;
}
#line 650 "wave_relay.lusl"
bool TryMakeWaveRelayChain(WaveRelay relay, float3 sourceWorld, out WaveConnectionChain outChain)
{
    outChain = LudusWaveRelayZero9();
    if (((relay.HasConflict == true) || (relay.SegmentCount < 2u)) || (relay.SegmentCount > 9u))
    {
#line 654 "wave_relay.lusl"
        return false;
    }
#line 655 "wave_relay.lusl"
    float3 beginWorld = sourceWorld;
    for (uint leg = 0u; leg < relay.SegmentCount; leg++)
    {
        uint segment = (relay.SegmentCount - 1u) - leg;
        float3 endWorld = relay.OriginsWorld[segment];
        if (TryAppendWaveConnectionLeg(outChain, beginWorld, endWorld, relay.RefractiveIndices[segment], (leg > 0u) && ((relay.ReflectionMask & (1u << (segment & 31u))) != 0u)) == false)
        {
#line 665 "wave_relay.lusl"
            return false;
        }
#line 666 "wave_relay.lusl"
        beginWorld = endWorld;
    }
    return true;
}
#line 672 "wave_relay.lusl"
WaveQuery EvaluateWaveBoundaryRelay(SceneContext scene, WaveRelay relay, float3 sourceWorld, float wavelengthWorld, WaveConnectionOperator connectionOperator, bool isConducting, out bool outIsAdmitted, inout WaveJonesAnisotropy inoutAnisotropy, out float3 outAxisXWorld, inout float2 inoutField)
{
#line 683 "wave_relay.lusl"
    outIsAdmitted = false;
    outAxisXWorld = float3(1.0f, 0.0f, 0.0f);
    if (((relay.HasConflict == true) || (relay.SegmentCount < 2u)) || (relay.SegmentCount > 9u))
    {
#line 686 "wave_relay.lusl"
        return WaveQuery::Ready;
    }
#line 687 "wave_relay.lusl"
    WaveConnectionChain chain;
    if (TryMakeWaveRelayChain(relay, sourceWorld, chain) == false)
    {
#line 689 "wave_relay.lusl"
        return WaveQuery::Invalid;
    }
#line 690 "wave_relay.lusl"
    outIsAdmitted = true;
    outAxisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0u]);
    return EvaluateWaveBoundaryChain(scene, chain, wavelengthWorld, connectionOperator, isConducting, inoutAnisotropy, inoutField);
}
#line 703 "wave_relay.lusl"
WaveQuery EvaluateWaveRelay(SceneContext scene, WaveRelay relay, float3 sourceWorld, float wavelengthWorld, WaveConnectionOperator connectionOperator, out bool outIsAdmitted, inout float2 inoutField)
{
#line 711 "wave_relay.lusl"
    WaveJonesAnisotropy ignoredAnisotropy = LudusWaveRelayZero0();
    float3 ignoredAxisXWorld;
    return EvaluateWaveBoundaryRelay(scene, relay, sourceWorld, wavelengthWorld, connectionOperator, false, outIsAdmitted, ignoredAnisotropy, ignoredAxisXWorld, inoutField);
}
#line 727 "wave_relay.lusl"
bool TryMakeDistantWaveRelayChain(SceneContext scene, WaveRelay relay, float3 towardLightWorld, float wavelengthWorld, out WaveConnectionChain outChain)
{
#line 733 "wave_relay.lusl"
    outChain = LudusWaveRelayZero9();
    if ((relay.SegmentCount < 2u) || (relay.SegmentCount > 9u))
    {
#line 735 "wave_relay.lusl"
        return false;
    }
#line 736 "wave_relay.lusl"
    float3 lastEventWorld = relay.OriginsWorld[relay.SegmentCount - 1u];
    float distanceWorld;
    if (TryMakeDistantWaveSourceDistance(scene, lastEventWorld, towardLightWorld, wavelengthWorld, distanceWorld) == false)
    {
        return false;
    }
#line 741 "wave_relay.lusl"
    bool isMade = TryMakeWaveRelayChain(relay, lastEventWorld + (towardLightWorld * distanceWorld), outChain);
    outChain.IsDistantSource = true;
    return isMade;
}
#line 748 "wave_relay.lusl"
WaveQuery EvaluateDistantWaveConnection(SceneContext scene, float3 receiverWorld, float3 towardLightWorld, float wavelengthWorld, WaveConnectionOperator connectionOperator, inout float2 inoutField)
{
#line 755 "wave_relay.lusl"
    WaveConnectionChain chain;
    if (TryMakeDistantWaveConnection(scene, receiverWorld, towardLightWorld, wavelengthWorld, chain) == false)
    {
#line 757 "wave_relay.lusl"
        return WaveQuery::Invalid;
    }
#line 758 "wave_relay.lusl"
    return EvaluateWaveChain(scene, chain, wavelengthWorld, connectionOperator, inoutField);
}
#line 761 "wave_relay.lusl"
WaveQuery EvaluateDistantWaveBoundaryRelay(SceneContext scene, WaveRelay relay, float3 towardLightWorld, float wavelengthWorld, WaveConnectionOperator connectionOperator, bool isConducting, out bool outIsAdmitted, inout WaveJonesAnisotropy inoutAnisotropy, out float3 outAxisXWorld, inout float2 inoutField)
{
#line 772 "wave_relay.lusl"
    outIsAdmitted = false;
    outAxisXWorld = float3(1.0f, 0.0f, 0.0f);
    if (((relay.HasConflict == true) || (relay.SegmentCount < 2u)) || (relay.SegmentCount > 9u))
    {
#line 775 "wave_relay.lusl"
        return WaveQuery::Ready;
    }
#line 776 "wave_relay.lusl"
    WaveConnectionChain chain;
    if (TryMakeDistantWaveRelayChain(scene, relay, towardLightWorld, wavelengthWorld, chain) == false)
    {
#line 778 "wave_relay.lusl"
        return WaveQuery::Invalid;
    }
#line 779 "wave_relay.lusl"
    outIsAdmitted = true;
    outAxisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0u]);
    return EvaluateWaveBoundaryChain(scene, chain, wavelengthWorld, connectionOperator, isConducting, inoutAnisotropy, inoutField);
}
#line 792 "wave_relay.lusl"
WaveQuery EvaluateDistantWaveRelay(SceneContext scene, WaveRelay relay, float3 towardLightWorld, float wavelengthWorld, WaveConnectionOperator connectionOperator, out bool outIsAdmitted, inout float2 inoutField)
{
#line 800 "wave_relay.lusl"
    WaveJonesAnisotropy ignoredAnisotropy = LudusWaveRelayZero0();
    float3 ignoredAxisXWorld;
    return EvaluateDistantWaveBoundaryRelay(scene, relay, towardLightWorld, wavelengthWorld, connectionOperator, false, outIsAdmitted, ignoredAnisotropy, ignoredAxisXWorld, inoutField);
}
// clang-format on
