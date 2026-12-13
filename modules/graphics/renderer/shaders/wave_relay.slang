#pragma once
// GPU edge connections and specular relays; included by wave_fraunhofer_diffraction.slang. See
// EvaluateWaveEdgeChain in wave_edge_diffraction.cpp and the relay functions in wave_connection.cpp for the
// declared fields and limits, and reference_path.cpp for attribution (Steinberg and Pharr 2026, Sections 3, 4.2
// and 5.2). Leg walks, edge fields, relay bookkeeping and coherent accumulation execute here on the GPU.

/// The scalar connection operator of an optical connection; the values of WT_OPTICAL_CONNECTION and
/// ReferenceOpticalConnection.
enum WaveConnectionOperator : uint
{
    AngularSpectrum = 0,
    UtdEdgeDiffraction = 1,
    FraunhoferEdgeDiffraction = 2,
    UtdMultipleEdgeDiffraction = 3,
};
/// The shared edge-connection driver relayed through a chain: each leg is the virtual straight connection a paraxial
/// observer in its medium sees (apparent-depth endpoints, wavelength in the medium) over the leg's own regions, and
/// the legs combine by single diffraction. UtdMultipleEdgeDiffraction also chains each leg's candidate edges. A one-leg
/// chain is the straight edge connection. With isRecordingTerms, a one-leg UTD chain also records its single-edge
/// terms in inoutTerms for wave-aware light sampling (CollectWaveSamplingTerms in wave_edge_diffraction.cpp): its
/// ballistic field at the receiver and each clear diffracted edge field at its diffraction point. With isConducting,
/// a UTD operator diffracts edges whose faces all conduct as conducting wedges and sets inoutAnisotropy to the
/// connection's anisotropic Jones part in the first leg's frame (MakeWaveConnectionAxis of its direction, carried
/// through the legs; EvaluateUtdConductingChainConnection in the CPU oracle). Failure preserves the outputs.
[noinline] WaveQuery EvaluateWaveEdgeBoundaryChain(SceneContext scene,
                                                   WaveConnectionChain chain,
                                                   float wavelengthWorld,
                                                   WaveConnectionOperator connectionOperator,
                                                   bool isRecordingTerms,
                                                   inout WaveSamplingTerms inoutTerms,
                                                   bool isConducting,
                                                   inout WaveJonesAnisotropy inoutAnisotropy,
                                                   inout float2 inoutField)
{
    bool isEdgeConducting = isConducting == true &&
                            connectionOperator != WaveConnectionOperator::FraunhoferEdgeDiffraction &&
                            isRecordingTerms == false;
    WaveJonesAnisotropy anisotropy = (WaveJonesAnisotropy)0;
    float distanceWorld;
    float endpointEscapeWorld;
    float roundoffWorld;
    WaveQuery status =
        MeasureWaveConnectionChain(chain, wavelengthWorld, distanceWorld, endpointEscapeWorld, roundoffWorld);
    if (status != WaveQuery::Ready)
        return status;
    float wavenumber = 2 * PI / wavelengthWorld;
    float sigmaWorldSquared = distanceWorld / wavenumber;
    // The same envelope cone as the angular-spectrum operator bounds which edges this connection sees.
    WaveEnvelope envelope = MakeWaveEnvelope(sigmaWorldSquared, distanceWorld, chain.IsDistantSource);
    // An astigmatic chain gives each leg its astigmatism and elliptical envelope (MakeWaveLegAstigmatism).
    WaveAstigmatism total = MeasureWaveAstigmatism(chain);
    WaveAstigmatism walker = MakeStigmaticWaveAstigmatism();
    float3 axisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0]);
    float handedness = 1;
    // Single diffraction along the chain: every leg's ballistic field, plus one leg's diffracted field with the other
    // legs ballistic.
    float ballisticProduct = 1;
    float2 diffracted = float2(0);
    float legStartWorld = 0;
    uint interaction = 0;
    for (uint leg = 0; leg < chain.LegCount; ++leg)
    {
        if (leg > 0)
            EnterWaveAstigmaticLeg(chain, leg, axisXWorld, handedness, walker);
        if (leg > 0 && TryCarryWaveConnectionFrame(chain.DirectionWorld[leg - 1],
                                                   chain.DirectionWorld[leg],
                                                   (chain.ReflectedEntryMask & (1u << leg)) != 0,
                                                   axisXWorld,
                                                   handedness) == false)
            return WaveQuery::Invalid;
        float refractiveIndex = chain.RefractiveIndex[leg];
        float legLengthWorld = chain.LengthWorld[leg];
        float3 beginWorld = chain.BeginWorld[leg];
        float3 directionWorld = chain.DirectionWorld[leg];
        float legStartReducedWorld = legStartWorld;
        legStartWorld += legLengthWorld / refractiveIndex;
        WaveAstigmatism legStart = walker;
        AdvanceWaveAstigmatism(legLengthWorld / refractiveIndex, walker);
        // Inside both endpoint escapes: the caller's own path traced this leg clear, and nothing diffracts.
        if (2 * endpointEscapeWorld >= legLengthWorld)
            continue;
        bool isAstigmatic = total.IsAstigmatic;
        float2 depthsReducedWorld = float2(legStartReducedWorld, distanceWorld);
        WaveLegAstigmatism astigmatism =
            MakeWaveLegAstigmatism(legStart, total, refractiveIndex, handedness, depthsReducedWorld);
        EllipticalCone cone =
            isAstigmatic == true
                ? MakeWaveAstigmaticLegEnvelopeCone(chain, leg, axisXWorld, astigmatism, depthsReducedWorld, wavenumber)
                : MakeWaveLegEnvelopeCone(envelope, chain, leg, axisXWorld, legStartReducedWorld);
        cone.NearWorld = endpointEscapeWorld;
        cone.FarWorld = legLengthWorld - endpointEscapeWorld;
        bool isBlocked;
        status = TraceWaveBallistic(scene, cone, uint2(WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE), isBlocked);
        if (status != WaveQuery::Ready)
            return status;
        float legBallistic = isBlocked == true ? 0 : 1;
        // A one-leg connection adds its edge fields to its ballistic field directly.
        float2 legField = float2(chain.LegCount == 1 ? legBallistic : 0, 0);
        WaveJonesAnisotropy legAnisotropy = (WaveJonesAnisotropy)0;
        bool isRecordingLeg = isRecordingTerms == true && chain.LegCount == 1;
        if (isRecordingLeg == true)
            AddWaveSamplingTerm(inoutTerms, legField, chain.EndWorld[leg]);
        // Apparent depth: the leg's medium sees the source and receiver at its index times their reduced distances.
        float legOffsetWorld = refractiveIndex * legStartReducedWorld;
        float remainingWorld = refractiveIndex * max(0.0, distanceWorld - legStartWorld);
        WaveEdgeConnection connection = (WaveEdgeConnection)0;
        connection.SourceWorld = beginWorld - directionWorld * legOffsetWorld;
        connection.ReceiverWorld = chain.EndWorld[leg] + directionWorld * remainingWorld;
        connection.DirectionWorld = directionWorld;
        connection.AxisXWorld = axisXWorld;
        connection.FrameHandedness = handedness;
        connection.DistanceWorld = refractiveIndex * distanceWorld;
        connection.WavelengthWorld = wavelengthWorld / refractiveIndex;
        connection.SigmaWorldSquared = sigmaWorldSquared;
        // The envelope's major radius at virtual depth z: an astigmatic leg's cone, extended to the virtual source.
        connection.EnvelopeRadiusWorld =
            isAstigmatic == true ? cone.RadiusWorld - cone.Slope * legOffsetWorld : envelope.SourceRadiusWorld;
        // Virtual depth is the index times reduced depth, so the cone grows by Slope / n per virtual metre.
        connection.EnvelopeSlope = isAstigmatic == true ? cone.Slope : envelope.Slope / refractiveIndex;
        connection.Astigmatism = astigmatism;
        connection.EnvelopeMinorToMajor = cone.MinorToMajor;
        connection.EnvelopeAxisXWorld = cone.AxisXWorld;
        connection.EndpointEscapeWorld = endpointEscapeWorld;
        connection.RoundoffWorld = roundoffWorld;
        connection.IsBallisticBlocked = isBlocked;
        connection.LegBeginWorld = legOffsetWorld;
        connection.LegEndWorld = legOffsetWorld + legLengthWorld;
        // Virtual depths are the index times reduced depths, as for the source and receiver.
        connection.WaistDepthWorld = chain.IsDistantSource == true ? refractiveIndex * distanceWorld : 0;
        connection.IsDistantSource = chain.IsDistantSource;
        // Edges at the endpoints' own surfaces lie inside their escapes and are not diffracted.
        float sourceEscapeWorld;
        bool isEscapeBlocked;
        bool isEntirelyBallistic;
        status = EscapeWaveOrigin(scene,
                                  cone,
                                  wavelengthWorld,
                                  false,
                                  sourceEscapeWorld,
                                  isEscapeBlocked,
                                  isEntirelyBallistic);
        if (status != WaveQuery::Ready)
            return status;
        bool hasRegions = isEntirelyBallistic == false;
        float receiverEscapeWorld = 0;
        if (hasRegions == true)
        {
            // The cone narrows towards the source: the receiver's probe uses a cylinder of the leg's far radius.
            EllipticalCone reverse = cone;
            reverse.OriginWorld = chain.EndWorld[leg];
            reverse.DirectionWorld = -directionWorld;
            reverse.RadiusWorld = cone.RadiusWorld + cone.Slope * legLengthWorld;
            reverse.Slope = 0;
            status = EscapeWaveOrigin(scene,
                                      reverse,
                                      wavelengthWorld,
                                      false,
                                      receiverEscapeWorld,
                                      isEscapeBlocked,
                                      isEntirelyBallistic);
            if (status != WaveQuery::Ready)
                return status;
            hasRegions = isEntirelyBallistic == false;
        }
        if (hasRegions == true)
        {
            cone.NearWorld = sourceEscapeWorld;
            cone.FarWorld = max(cone.NearWorld, legLengthWorld - receiverEscapeWorld);
            bool isLegComplete = false;
            // Each leg chains only its own candidates; regions are counted from the leg's first.
            bool isMultipleEdge =
                connectionOperator == WaveConnectionOperator::UtdMultipleEdgeDiffraction && isRecordingLeg == false;
            UtdChainCandidates candidates;
            candidates.Count = 0;
            candidates.CurrentRegion = 0;
            candidates.RegionCount = 0;
            candidates.LastRegion = 0;
            for (; interaction < LUDUS_WAVE_CONNECTION_REGIONS; ++interaction)
            {
                if (cone.NearWorld >= cone.FarWorld)
                {
                    isLegComplete = true;
                    break;
                }
                WaveInteractionRegion region = (WaveInteractionRegion)0;
                status = FindWaveInteractionRegion(scene, cone, region);
                if (status != WaveQuery::Ready)
                    return status;
                if (region.TriangleCount == 0)
                {
                    isLegComplete = true;
                    break;
                }
                // Operators measure depths from the virtual source on the same axis.
                WaveInteractionRegion virtualRegion = region;
                virtualRegion.Frustum.OriginWorld = connection.SourceWorld;
                // Projections use the leg's frame; an elliptical cone's major axis need not be its first axis.
                virtualRegion.Frustum.AxisXWorld = axisXWorld;
                virtualRegion.Frustum.NearWorld = region.Frustum.NearWorld + legOffsetWorld;
                virtualRegion.Frustum.FarWorld = region.Frustum.FarWorld + legOffsetWorld;
                if (connectionOperator == WaveConnectionOperator::FraunhoferEdgeDiffraction && isRecordingLeg == false)
                    status = AddFraunhoferRegionFields(scene, connection, virtualRegion, legField);
                else
                    status = AddUtdRegionEdgeFields(scene,
                                                    connection,
                                                    virtualRegion,
                                                    isMultipleEdge,
                                                    candidates,
                                                    isRecordingLeg,
                                                    inoutTerms,
                                                    legField,
                                                    isEdgeConducting,
                                                    legAnisotropy);
                if (status != WaveQuery::Ready)
                    return status;
                ++candidates.CurrentRegion;
                float nextNearWorld = asfloat(asuint(region.Frustum.FarWorld) + 1);
                cone.NearWorld = min(cone.FarWorld, nextNearWorld);
                if (cone.FarWorld - cone.NearWorld > LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld)
                {
                    // Skip geometry that continues straight past the region, as the angular-spectrum operator does.
                    EllipticalCone skip = cone;
                    skip.OriginWorld = beginWorld + directionWorld * cone.NearWorld;
                    skip.RadiusWorld = cone.RadiusWorld + cone.Slope * cone.NearWorld;
                    skip.FarWorld = cone.FarWorld - cone.NearWorld;
                    skip.NearWorld = min(skip.FarWorld, endpointEscapeWorld);
                    float skippedWorld;
                    status = EscapeWaveOrigin(scene,
                                              skip,
                                              wavelengthWorld,
                                              false,
                                              skippedWorld,
                                              isEscapeBlocked,
                                              isEntirelyBallistic);
                    if (status != WaveQuery::Ready)
                        return status;
                    cone.NearWorld =
                        isEntirelyBallistic == true ? cone.FarWorld : min(cone.FarWorld, cone.NearWorld + skippedWorld);
                }
            }
            if (isLegComplete == false)
                return WaveQuery::PropagationCapacity;
            ++interaction;
            if (isMultipleEdge == true)
            {
                status = AddUtdChainFields(scene, connection, candidates, legField, isEdgeConducting, legAnisotropy);
                if (status != WaveQuery::Ready)
                    return status;
            }
        }
        if (chain.LegCount == 1)
        {
            inoutField = legField;
            if (isEdgeConducting == true)
                inoutAnisotropy = legAnisotropy;
            return WaveQuery::Ready;
        }
        diffracted = diffracted * legBallistic + legField * ballisticProduct;
        if (isEdgeConducting == true)
        {
            // Single diffraction: the anisotropy of one leg's edges with the other legs ballistic.
            anisotropy.Linear = anisotropy.Linear * legBallistic + legAnisotropy.Linear * ballisticProduct;
            anisotropy.Diagonal = anisotropy.Diagonal * legBallistic + legAnisotropy.Diagonal * ballisticProduct;
            anisotropy.Rotation = anisotropy.Rotation * legBallistic + legAnisotropy.Rotation * ballisticProduct;
        }
        ballisticProduct *= legBallistic;
    }
    inoutField = float2(ballisticProduct + diffracted.x, diffracted.y);
    if (isEdgeConducting == true)
        inoutAnisotropy = anisotropy;
    return WaveQuery::Ready;
}
/// The absorbing EvaluateWaveEdgeBoundaryChain: every edge absorbs, and the connection is scalar.
WaveQuery EvaluateWaveEdgeChain(SceneContext scene,
                                WaveConnectionChain chain,
                                float wavelengthWorld,
                                WaveConnectionOperator connectionOperator,
                                bool isRecordingTerms,
                                inout WaveSamplingTerms inoutTerms,
                                inout float2 inoutField)
{
    WaveJonesAnisotropy ignoredAnisotropy = (WaveJonesAnisotropy)0;
    return EvaluateWaveEdgeBoundaryChain(scene,
                                         chain,
                                         wavelengthWorld,
                                         connectionOperator,
                                         isRecordingTerms,
                                         inoutTerms,
                                         false,
                                         ignoredAnisotropy,
                                         inoutField);
}
/// Ballistic field plus coherent single-edge UTD fields, relative to the unobstructed free-space field.
/// Accepts and rejects the same inputs as EvaluateWaveConnectionToReceiver; failure preserves the output.
WaveQuery EvaluateUtdConnectionToReceiver(SceneContext scene,
                                          float3 sourceWorld,
                                          float3 receiverWorld,
                                          float3 directionWorld,
                                          float distanceWorld,
                                          float wavelengthWorld,
                                          inout float2 inoutField)
{
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeChain(scene,
                                 MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld),
                                 wavelengthWorld,
                                 WaveConnectionOperator::UtdEdgeDiffraction,
                                 false,
                                 ignoredTerms,
                                 inoutField);
}
/// The multiple-edge UTD connection: the single-edge fields plus the chains of two to LUDUS_WAVE_UTD_MAX_CHAIN_EDGES
/// edges in successive regions (EvaluateUtdMultipleEdgeConnectionToReceiver in the CPU oracle). Too many candidate
/// edges return Capacity; failure preserves the output.
WaveQuery EvaluateUtdMultipleEdgeConnectionToReceiver(SceneContext scene,
                                                      float3 sourceWorld,
                                                      float3 receiverWorld,
                                                      float3 directionWorld,
                                                      float distanceWorld,
                                                      float wavelengthWorld,
                                                      inout float2 inoutField)
{
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeChain(scene,
                                 MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld),
                                 wavelengthWorld,
                                 WaveConnectionOperator::UtdMultipleEdgeDiffraction,
                                 false,
                                 ignoredTerms,
                                 inoutField);
}
/// Ballistic field plus the coherent Fraunhofer boundary-diffraction waves of each region's projected obstacle,
/// relative to the unobstructed Gaussian beam. Accepts and rejects the same inputs as
/// EvaluateWaveConnectionToReceiver; failure preserves the output.
WaveQuery EvaluateFraunhoferConnectionToReceiver(SceneContext scene,
                                                 float3 sourceWorld,
                                                 float3 receiverWorld,
                                                 float3 directionWorld,
                                                 float distanceWorld,
                                                 float wavelengthWorld,
                                                 inout float2 inoutField)
{
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeChain(scene,
                                 MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld),
                                 wavelengthWorld,
                                 WaveConnectionOperator::FraunhoferEdgeDiffraction,
                                 false,
                                 ignoredTerms,
                                 inoutField);
}
/// The single-edge UTD terms of the straight connection from sourceWorld to receiverWorld (CollectWaveSamplingTerms in
/// wave_edge_diffraction.cpp). Fails as EvaluateUtdConnectionToReceiver does and then preserves inoutTerms.
WaveQuery CollectWaveSamplingTerms(SceneContext scene,
                                   float3 sourceWorld,
                                   float3 receiverWorld,
                                   float3 directionWorld,
                                   float distanceWorld,
                                   float wavelengthWorld,
                                   inout WaveSamplingTerms inoutTerms)
{
    WaveSamplingTerms terms = BeginWaveSamplingTerms();
    float2 field = float2(0);
    WaveQuery status =
        EvaluateWaveEdgeChain(scene,
                              MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld),
                              wavelengthWorld,
                              WaveConnectionOperator::UtdEdgeDiffraction,
                              true,
                              terms,
                              field);
    if (status == WaveQuery::Ready)
        inoutTerms = terms;
    return status;
}
/// Wave-aware light sampling's model of the emitter triangle with corners corner0World, corner1World and corner2World
/// seen from receiverWorld (SampleWaveLightPoint in reference_path.cpp): the single-edge UTD terms of the straight
/// connection from the triangle's centroid to the receiver. A connection whose terms cannot be collected, or with
/// fewer than two of them, gives the classical model.
WaveSamplingModel MakeWaveLightSamplingModel(SceneContext scene,
                                             float3 corner0World,
                                             float3 corner1World,
                                             float3 corner2World,
                                             float3 receiverWorld,
                                             float wavelengthWorld)
{
    float3 centroidWorld = (corner0World + corner1World + corner2World) * WAVE_SAMPLING_CENTROID_WEIGHT;
    float3 offsetWorld = receiverWorld - centroidWorld;
    float distanceWorld = length(offsetWorld);
    if ((distanceWorld > 0) == false || isfinite(distanceWorld) == false)
        return MakeClassicalWaveSamplingModel();
    WaveSamplingTerms terms = BeginWaveSamplingTerms();
    if (CollectWaveSamplingTerms(scene,
                                 centroidWorld,
                                 receiverWorld,
                                 offsetWorld / distanceWorld,
                                 distanceWorld,
                                 wavelengthWorld,
                                 terms) != WaveQuery::Ready)
        return MakeClassicalWaveSamplingModel();
    return MakeWaveSamplingModel(terms, corner0World, corner1World, corner2World, wavelengthWorld);
}
/// The connection of `connectionOperator` through the chain's interface events; with isConducting, a UTD operator's
/// conducting edges set inoutAnisotropy (EvaluateWaveEdgeBoundaryChain). Failure preserves the outputs.
WaveQuery EvaluateWaveBoundaryChain(SceneContext scene,
                                    WaveConnectionChain chain,
                                    float wavelengthWorld,
                                    WaveConnectionOperator connectionOperator,
                                    bool isConducting,
                                    inout WaveJonesAnisotropy inoutAnisotropy,
                                    inout float2 inoutField)
{
    if (connectionOperator == WaveConnectionOperator::AngularSpectrum)
        return EvaluateWaveChainConnection(scene, chain, wavelengthWorld, inoutField);
    WaveSamplingTerms ignoredTerms = BeginWaveSamplingTerms();
    return EvaluateWaveEdgeBoundaryChain(scene,
                                         chain,
                                         wavelengthWorld,
                                         connectionOperator,
                                         false,
                                         ignoredTerms,
                                         isConducting,
                                         inoutAnisotropy,
                                         inoutField);
}
/// The connection of `connectionOperator` through the chain's interface events. Failure preserves the output.
WaveQuery EvaluateWaveChain(SceneContext scene,
                            WaveConnectionChain chain,
                            float wavelengthWorld,
                            WaveConnectionOperator connectionOperator,
                            inout float2 inoutField)
{
    WaveJonesAnisotropy ignoredAnisotropy = (WaveJonesAnisotropy)0;
    return EvaluateWaveBoundaryChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     connectionOperator,
                                     false,
                                     ignoredAnisotropy,
                                     inoutField);
}

/// Camera segments of a specular chain since the last non-specular vertex (or the camera); see
/// ReferenceOpticalRelay in reference_data.h.
struct WaveRelay
{
    /// Start of each camera segment: the receiver's offset ray origin, then each glass event's surface position.
    float3 OriginsWorld[LUDUS_WAVE_CONNECTION_LEGS];
    /// Real index of each segment's medium; zero until an event on that segment infers it.
    float RefractiveIndices[LUDUS_WAVE_CONNECTION_LEGS];
    /// Bit i: the event that ends segment i reflects; otherwise it transmits.
    uint ReflectionMask;
    /// Segments begun: one more than the glass events recorded.
    uint SegmentCount;
    /// Two events disagreed about a segment's medium, or the chain needs more than LUDUS_WAVE_CONNECTION_LEGS legs.
    bool HasConflict;
};
/// Start a chain whose first camera segment begins at the receiver `originWorld`.
WaveRelay BeginWaveRelay(float3 originWorld)
{
    WaveRelay relay = (WaveRelay)0;
    relay.OriginsWorld[0] = originWorld;
    relay.SegmentCount = 1;
    return relay;
}
/// Record a glass event at the end of the current camera segment (AppendWaveRelayEvent in wave_connection.cpp): a
/// solid dielectric of index eta fills the viewer's side when isViewerInside; a reflection stays on that side and a
/// transmission crosses. A thin dielectric has air on both sides.
void AppendWaveRelayEvent(inout WaveRelay inoutRelay,
                          bool isSolid,
                          float eta,
                          bool isViewerInside,
                          bool isReflected,
                          float3 nextOriginWorld)
{
    if (inoutRelay.SegmentCount == 0 || inoutRelay.SegmentCount >= LUDUS_WAVE_CONNECTION_LEGS)
    {
        inoutRelay.HasConflict = true;
        return;
    }
    float incomingIndex = isSolid == true && isViewerInside == true ? eta : 1;
    bool isOutgoingInside = isReflected == true ? isViewerInside : isViewerInside == false;
    float outgoingIndex = isSolid == true && isOutgoingInside == true ? eta : 1;
    uint segment = inoutRelay.SegmentCount - 1;
    if (inoutRelay.RefractiveIndices[segment] != 0 && inoutRelay.RefractiveIndices[segment] != incomingIndex)
        inoutRelay.HasConflict = true;
    inoutRelay.RefractiveIndices[segment] = incomingIndex;
    if (isReflected == true)
        inoutRelay.ReflectionMask |= 1u << segment;
    inoutRelay.OriginsWorld[segment + 1] = nextOriginWorld;
    inoutRelay.RefractiveIndices[segment + 1] = outgoingIndex;
    inoutRelay.SegmentCount = segment + 2;
}
/// The light-ordered chain from `sourceWorld` back through the relay's glass events to its receiver. False for a
/// conflicting relay, one with no glass event or degenerate legs.
bool TryMakeWaveRelayChain(WaveRelay relay, float3 sourceWorld, out WaveConnectionChain outChain)
{
    outChain = (WaveConnectionChain)0;
    if (relay.HasConflict == true || relay.SegmentCount < 2 || relay.SegmentCount > LUDUS_WAVE_CONNECTION_LEGS)
        return false;
    float3 beginWorld = sourceWorld;
    for (uint leg = 0; leg < relay.SegmentCount; ++leg)
    {
        uint segment = relay.SegmentCount - 1 - leg;
        float3 endWorld = relay.OriginsWorld[segment];
        if (TryAppendWaveConnectionLeg(outChain,
                                       beginWorld,
                                       endWorld,
                                       relay.RefractiveIndices[segment],
                                       leg > 0 && (relay.ReflectionMask & (1u << segment)) != 0) == false)
            return false;
        beginWorld = endWorld;
    }
    return true;
}
/// EvaluateWaveRelay with the conducting edge model: with isConducting, a UTD operator's conducting edges set
/// inoutAnisotropy in the frame of outAxisXWorld across the chain's first leg, which starts at the light.
WaveQuery EvaluateWaveBoundaryRelay(SceneContext scene,
                                    WaveRelay relay,
                                    float3 sourceWorld,
                                    float wavelengthWorld,
                                    WaveConnectionOperator connectionOperator,
                                    bool isConducting,
                                    out bool outIsAdmitted,
                                    inout WaveJonesAnisotropy inoutAnisotropy,
                                    out float3 outAxisXWorld,
                                    inout float2 inoutField)
{
    outIsAdmitted = false;
    outAxisXWorld = float3(1, 0, 0);
    if (relay.HasConflict == true || relay.SegmentCount < 2 || relay.SegmentCount > LUDUS_WAVE_CONNECTION_LEGS)
        return WaveQuery::Ready;
    WaveConnectionChain chain;
    if (TryMakeWaveRelayChain(relay, sourceWorld, chain) == false)
        return WaveQuery::Invalid;
    outIsAdmitted = true;
    outAxisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0]);
    return EvaluateWaveBoundaryChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     connectionOperator,
                                     isConducting,
                                     inoutAnisotropy,
                                     inoutField);
}
/// Field of the light's connection from sourceWorld, relayed through the glass events to the receiver, divided by the
/// unobstructed field of the same chain. Ready with outIsAdmitted false rejects the relay's media
/// (LUDUS_SCENE_FAILURE_WAVE_INTERFACE); other failures preserve the field.
WaveQuery EvaluateWaveRelay(SceneContext scene,
                            WaveRelay relay,
                            float3 sourceWorld,
                            float wavelengthWorld,
                            WaveConnectionOperator connectionOperator,
                            out bool outIsAdmitted,
                            inout float2 inoutField)
{
    WaveJonesAnisotropy ignoredAnisotropy = (WaveJonesAnisotropy)0;
    float3 ignoredAxisXWorld;
    return EvaluateWaveBoundaryRelay(scene,
                                     relay,
                                     sourceWorld,
                                     wavelengthWorld,
                                     connectionOperator,
                                     false,
                                     outIsAdmitted,
                                     ignoredAnisotropy,
                                     ignoredAxisXWorld,
                                     inoutField);
}
/// The distant chain of a source in the unit direction towardLightWorld, along which the relay's last camera segment
/// escaped, relayed back through the glass events (TryMakeDistantWaveRelayChain in wave_connection.cpp): from the
/// virtual source plane beyond the last event. False where TryMakeWaveRelayChain is, or for a plane that is not finite.
bool TryMakeDistantWaveRelayChain(SceneContext scene,
                                  WaveRelay relay,
                                  float3 towardLightWorld,
                                  float wavelengthWorld,
                                  out WaveConnectionChain outChain)
{
    outChain = (WaveConnectionChain)0;
    if (relay.SegmentCount < 2 || relay.SegmentCount > LUDUS_WAVE_CONNECTION_LEGS)
        return false;
    float3 lastEventWorld = relay.OriginsWorld[relay.SegmentCount - 1];
    float distanceWorld;
    if (TryMakeDistantWaveSourceDistance(scene, lastEventWorld, towardLightWorld, wavelengthWorld, distanceWorld) ==
        false)
        return false;
    bool isMade = TryMakeWaveRelayChain(relay, lastEventWorld + towardLightWorld * distanceWorld, outChain);
    outChain.IsDistantSource = true;
    return isMade;
}
/// Field of a distant (directional or environment) light in the unit direction towardLightWorld at receiverWorld,
/// divided by its unobstructed beam: the connection of `connectionOperator` from the light's virtual source plane
/// (render-graph-authoring.md, "Distant and environment emission"). Failure preserves the output.
WaveQuery EvaluateDistantWaveConnection(SceneContext scene,
                                        float3 receiverWorld,
                                        float3 towardLightWorld,
                                        float wavelengthWorld,
                                        WaveConnectionOperator connectionOperator,
                                        inout float2 inoutField)
{
    WaveConnectionChain chain;
    if (TryMakeDistantWaveConnection(scene, receiverWorld, towardLightWorld, wavelengthWorld, chain) == false)
        return WaveQuery::Invalid;
    return EvaluateWaveChain(scene, chain, wavelengthWorld, connectionOperator, inoutField);
}
/// EvaluateDistantWaveRelay with the conducting edge model, as EvaluateWaveBoundaryRelay.
WaveQuery EvaluateDistantWaveBoundaryRelay(SceneContext scene,
                                           WaveRelay relay,
                                           float3 towardLightWorld,
                                           float wavelengthWorld,
                                           WaveConnectionOperator connectionOperator,
                                           bool isConducting,
                                           out bool outIsAdmitted,
                                           inout WaveJonesAnisotropy inoutAnisotropy,
                                           out float3 outAxisXWorld,
                                           inout float2 inoutField)
{
    outIsAdmitted = false;
    outAxisXWorld = float3(1, 0, 0);
    if (relay.HasConflict == true || relay.SegmentCount < 2 || relay.SegmentCount > LUDUS_WAVE_CONNECTION_LEGS)
        return WaveQuery::Ready;
    WaveConnectionChain chain;
    if (TryMakeDistantWaveRelayChain(scene, relay, towardLightWorld, wavelengthWorld, chain) == false)
        return WaveQuery::Invalid;
    outIsAdmitted = true;
    outAxisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0]);
    return EvaluateWaveBoundaryChain(scene,
                                     chain,
                                     wavelengthWorld,
                                     connectionOperator,
                                     isConducting,
                                     inoutAnisotropy,
                                     inoutField);
}
/// Field of a distant light in the unit direction towardLightWorld, along which the relay's last camera segment
/// escaped, relayed back through the glass events to the receiver. Ready with outIsAdmitted false rejects the relay's
/// media (LUDUS_SCENE_FAILURE_WAVE_INTERFACE); other failures preserve the field.
WaveQuery EvaluateDistantWaveRelay(SceneContext scene,
                                   WaveRelay relay,
                                   float3 towardLightWorld,
                                   float wavelengthWorld,
                                   WaveConnectionOperator connectionOperator,
                                   out bool outIsAdmitted,
                                   inout float2 inoutField)
{
    WaveJonesAnisotropy ignoredAnisotropy = (WaveJonesAnisotropy)0;
    float3 ignoredAxisXWorld;
    return EvaluateDistantWaveBoundaryRelay(scene,
                                            relay,
                                            towardLightWorld,
                                            wavelengthWorld,
                                            connectionOperator,
                                            false,
                                            outIsAdmitted,
                                            ignoredAnisotropy,
                                            ignoredAxisXWorld,
                                            inoutField);
}
