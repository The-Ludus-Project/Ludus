#pragma once
#include "wave_connection_layout.h"
#include "wave_scene_queries.slang"
// See wave_connection.cpp for attribution, declared Gaussian-mode coupling and the scalar paraxial departure, and
// wave_edge_diffraction.cpp for the UTD edge operator included at the end of this file.
// All FFT propagation, geometry coverage and coherent accumulation execute here on the GPU.
static const float WAVE_CONNECTION_FRAME_HELPER_COSINE = 0.9;
static const float WAVE_CONNECTION_MAX_WAVELENGTH_TO_DISTANCE = 1.0 / 32;
static const float WAVE_CONNECTION_UNIT_TOLERANCE = 0.000001;
struct WaveConnectionGrid
{
    float2 Values[LUDUS_WAVE_CONNECTION_CELLS];
};
/// Adapter uses the same fixed-mip endpoint coverage as ordinary scene visibility.
bool IsWaveTriangleCovered(SceneContext scene, uint triangleIndex, float2 barycentric);
/// Whether the triangle's material is a conductor (Conductor or AnisotropicMetal): the material class whose edges
/// diffract as conducting wedges under the conducting edge model (IsWaveTriangleConducting in the CPU oracle).
bool IsWaveTriangleConducting(SceneContext scene, uint triangleIndex);
#include "wave_field.slang"
#include "wave_polarization.slang"
/// The principal square root, with a nonnegative real part.
float2 ComputeWaveFieldSquareRoot(float2 value)
{
    float angle = atan2(value.y, value.x) * 0.5;
    return sqrt(length(value)) * float2(cos(angle), sin(angle));
}
void TransformWaveLine(inout WaveConnectionGrid inoutGrid, uint offset, uint stride, bool isInverse)
{
    uint reversed = 0;
    for (uint index = 1; index < LUDUS_WAVE_CONNECTION_AXIS; ++index)
    {
        uint bit = LUDUS_WAVE_CONNECTION_AXIS / 2;
        while ((reversed & bit) != 0)
        {
            reversed ^= bit;
            bit >>= 1;
        }
        reversed ^= bit;
        if (index < reversed)
        {
            float2 saved = inoutGrid.Values[offset + index * stride];
            inoutGrid.Values[offset + index * stride] = inoutGrid.Values[offset + reversed * stride];
            inoutGrid.Values[offset + reversed * stride] = saved;
        }
    }
    for (uint length = 2; length <= LUDUS_WAVE_CONNECTION_AXIS; length *= 2)
    {
        float2 step = MakeWavePhase((isInverse == true ? 2 : -2) * PI / float(length));
        for (uint first = 0; first < LUDUS_WAVE_CONNECTION_AXIS; first += length)
        {
            float2 twiddle = float2(1, 0);
            for (uint index = 0; index < length / 2; ++index)
            {
                uint left = offset + (first + index) * stride;
                uint right = left + length / 2 * stride;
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
        for (uint index = 0; index < LUDUS_WAVE_CONNECTION_AXIS; ++index)
            inoutGrid.Values[offset + index * stride] /= float(LUDUS_WAVE_CONNECTION_AXIS);
    }
}
void TransformWaveGrid(inout WaveConnectionGrid inoutGrid, bool isInverse)
{
    for (uint row = 0; row < LUDUS_WAVE_CONNECTION_AXIS; ++row)
        TransformWaveLine(inoutGrid, row * LUDUS_WAVE_CONNECTION_AXIS, 1, isInverse);
    for (uint column = 0; column < LUDUS_WAVE_CONNECTION_AXIS; ++column)
        TransformWaveLine(inoutGrid, column, LUDUS_WAVE_CONNECTION_AXIS, isInverse);
}
/// Propagate the lattice over a reduced distance. An astigmatic chain (isAstigmatic) gives the step's reduced-distance
/// matrix distanceMatrixWorld (xx, xy, yy) in place of distanceWorld, and its lattice a half width per axis.
[noinline] void PropagateWaveGrid(inout WaveConnectionGrid inoutGrid,
                                  float distanceWorld,
                                  float wavelengthWorld,
                                  float2 halfWidthWorld,
                                  float3 distanceMatrixWorld,
                                  bool isAstigmatic)
{
    TransformWaveGrid(inoutGrid, false);
    for (uint y = 0; y < LUDUS_WAVE_CONNECTION_AXIS; ++y)
    {
        float frequencyY = float(y <= LUDUS_WAVE_CONNECTION_AXIS / 2 ? int(y) : int(y) - LUDUS_WAVE_CONNECTION_AXIS) /
                           (2 * halfWidthWorld.y);
        for (uint x = 0; x < LUDUS_WAVE_CONNECTION_AXIS; ++x)
        {
            float frequencyX =
                float(x <= LUDUS_WAVE_CONNECTION_AXIS / 2 ? int(x) : int(x) - LUDUS_WAVE_CONNECTION_AXIS) /
                (2 * halfWidthWorld.x);
            // The paraxial transfer function exp(-i pi lambda f^T D f) of a matrix reduced distance D.
            float phase = isAstigmatic == true ? -PI * wavelengthWorld *
                                                     (distanceMatrixWorld.x * frequencyX * frequencyX +
                                                      2 * distanceMatrixWorld.y * frequencyX * frequencyY +
                                                      distanceMatrixWorld.z * frequencyY * frequencyY)
                                               : -PI * wavelengthWorld * distanceWorld *
                                                     (frequencyX * frequencyX + frequencyY * frequencyY);
            uint cell = y * LUDUS_WAVE_CONNECTION_AXIS + x;
            inoutGrid.Values[cell] = MultiplyWaveField(inoutGrid.Values[cell], MakeWavePhase(phase));
        }
    }
    TransformWaveGrid(inoutGrid, true);
}
float2 EvaluateWaveGaussian(float radiusSquaredWorld, float distanceWorld, float sigmaWorldSquared, float wavenumber)
{
    float correlation = distanceWorld / wavenumber;
    float denominator = sigmaWorldSquared * sigmaWorldSquared + correlation * correlation;
    float amplitude = exp(-radiusSquaredWorld * sigmaWorldSquared / (2 * denominator));
    float2 normalization =
        float2(sigmaWorldSquared * sigmaWorldSquared, -sigmaWorldSquared * correlation) / denominator;
    return amplitude *
           MultiplyWaveField(normalization, MakeWavePhase(radiusSquaredWorld * correlation / (2 * denominator)));
}
bool IsWavePointBlocked(SceneContext scene, WaveInteractionRegion region, float2 positionPlaneWorld)
{
    float3 axisXWorld = region.Frustum.AxisXWorld;
    float3 axisYWorld = cross(region.Frustum.DirectionWorld, axisXWorld);
    for (uint slot = 0; slot < region.TriangleCount; ++slot)
    {
        uint triangleIndex = region.Triangles[slot];
        TriangleData triangle = GetTriangle(scene, triangleIndex);
        float3 first = triangle.Position0World - region.Frustum.OriginWorld;
        float3 second = triangle.Position1World - region.Frustum.OriginWorld;
        float3 third = triangle.Position2World - region.Frustum.OriginWorld;
        float2 a = float2(dot(first, axisXWorld), dot(first, axisYWorld)) - positionPlaneWorld;
        float2 b = float2(dot(second, axisXWorld), dot(second, axisYWorld)) - positionPlaneWorld;
        float2 c = float2(dot(third, axisXWorld), dot(third, axisYWorld)) - positionPlaneWorld;
        float3 weights = float3(ComputeDifferenceOfProducts(b.x, c.y, b.y, c.x),
                                ComputeDifferenceOfProducts(c.x, a.y, c.y, a.x),
                                ComputeDifferenceOfProducts(a.x, b.y, a.y, b.x));
        float sum = weights.x + weights.y + weights.z;
        bool hasNegative = any(weights < 0) == true;
        bool hasPositive = any(weights > 0) == true;
        if (sum == 0 || (hasNegative == true && hasPositive == true))
            continue;
        if (IsWaveTriangleCovered(scene, triangleIndex, weights.yz / sum) == true)
            return true;
    }
    return false;
}
/// No excluded triangle: the ballistic segment tests every triangle.
static const uint WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE = 0xffffffff;
/// Trace the zero-radius centre ray of rayCone, ignoring the one or two triangles in `excluded`.
[noinline] WaveQuery
TraceWaveBallistic(SceneContext scene, EllipticalCone rayCone, uint2 excluded, out bool outIsBlocked)
{
    outIsBlocked = false;
    rayCone.RadiusWorld = 0;
    rayCone.Slope = 0;
    // A ray has no cross-section: an astigmatic envelope's ellipse would only condition the bounds test worse.
    rayCone.MinorToMajor = 1;
    uint nodeCount = GetGeometryHierarchyNodeCount(scene);
    uint stack[LUDUS_REFERENCE_STACK_SIZE];
    uint stackCount = nodeCount == 0 ? 0 : 1;
    stack[0] = 0;
    while (stackCount > 0)
    {
        uint nodeIndex = stack[--stackCount];
        GeometryHierarchyNode node = GetGeometryHierarchyNode(scene, nodeIndex);
        if (nodeIndex >= nodeCount || node.IsValid == false)
            return WaveQuery::Invalid;
        bool canIntersect;
        if (TryTestEllipticalConeBounds(rayCone, node.MinimumWorld, node.MaximumWorld, canIntersect) == false)
            return WaveQuery::Invalid;
        if (canIntersect == false)
            continue;
        if (node.TriangleCount == 0)
        {
            if (stackCount > LUDUS_REFERENCE_STACK_SIZE - 2)
                return WaveQuery::Invalid;
            stack[stackCount++] = node.Right;
            stack[stackCount++] = node.Left;
            continue;
        }
        for (uint slot = 0; slot < node.TriangleCount; ++slot)
        {
            uint triangleIndex = GetGeometryHierarchyTriangle(scene, node.FirstTriangle + slot);
            TriangleData triangle = GetTriangle(scene, triangleIndex);
            if (triangle.IsValid == false)
                return WaveQuery::Invalid;
            if (triangleIndex == excluded.x || triangleIndex == excluded.y)
                continue;
            ConeTriangle geometry;
            geometry.FirstWorld = triangle.Position0World;
            geometry.SecondWorld = triangle.Position1World;
            geometry.ThirdWorld = triangle.Position2World;
            ConeTriangleIntersection intersection = (ConeTriangleIntersection)0;
            if (TryIntersectEllipticalConeTriangle(rayCone, geometry, intersection) == false)
                return WaveQuery::Invalid;
            if (intersection.IsHit == true &&
                IsWaveTriangleCovered(scene, triangleIndex, intersection.NearBarycentric.yz) == true)
            {
                outIsBlocked = true;
                return WaveQuery::Ready;
            }
        }
    }
    return WaveQuery::Ready;
}
/// shouldTraceBallistic also tests the centre ray across the skipped span and stops when it is blocked.
[noinline] WaveQuery EscapeWaveOrigin(SceneContext scene,
                                      EllipticalCone cone,
                                      float wavelengthWorld,
                                      bool shouldTraceBallistic,
                                      out float outDistanceWorld,
                                      out bool outIsBlocked,
                                      out bool outIsEntirelyBallistic)
{
    float distanceWorld = cone.NearWorld;
    float previousWorld = distanceWorld;
    float maximumBallisticWorld =
        max(cone.NearWorld, min(cone.FarWorld, LUDUS_WAVE_CONNECTION_MAX_BALLISTIC_WAVELENGTHS * wavelengthWorld));
    outDistanceWorld = 0;
    outIsBlocked = false;
    outIsEntirelyBallistic = false;
    for (uint attempt = 0; attempt < LUDUS_WAVE_CONNECTION_ESCAPE_ATTEMPTS; ++attempt)
    {
        EllipticalCone segment = cone;
        segment.NearWorld = previousWorld;
        segment.FarWorld = distanceWorld;
        if (shouldTraceBallistic == true && distanceWorld > previousWorld)
        {
            WaveQuery status =
                TraceWaveBallistic(scene, segment, uint2(WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE), outIsBlocked);
            if (status != WaveQuery::Ready || outIsBlocked == true)
                return status;
        }
        segment.NearWorld = distanceWorld;
        segment.FarWorld = min(cone.FarWorld, distanceWorld + cone.NearWorld);
        bool hasHit;
        WaveQuery status = TestWaveInteraction(scene, segment, hasHit);
        if (status != WaveQuery::Ready)
            return status;
        if (hasHit == false)
        {
            outDistanceWorld = distanceWorld;
            return WaveQuery::Ready;
        }
        if (distanceWorld >= maximumBallisticWorld)
        {
            segment.NearWorld = distanceWorld;
            segment.FarWorld = cone.FarWorld;
            outIsEntirelyBallistic = true;
            if (shouldTraceBallistic == false)
                return WaveQuery::Ready;
            return TraceWaveBallistic(scene, segment, uint2(WAVE_CONNECTION_NO_EXCLUDED_TRIANGLE), outIsBlocked);
        }
        previousWorld = distanceWorld;
        distanceWorld = min(maximumBallisticWorld, distanceWorld * LUDUS_WAVE_CONNECTION_BALLISTIC_SCALE);
    }
    return WaveQuery::EscapeCapacity;
}
/// A light-to-receiver connection through zero or more specular interface events, as straight legs ordered from the
/// light; see WaveConnectionChain in wave_connection.h.
struct WaveConnectionChain
{
    float3 BeginWorld[LUDUS_WAVE_CONNECTION_LEGS];
    /// Offset end of each leg, where its far endpoint escape starts.
    float3 EndWorld[LUDUS_WAVE_CONNECTION_LEGS];
    float3 DirectionWorld[LUDUS_WAVE_CONNECTION_LEGS];
    float LengthWorld[LUDUS_WAVE_CONNECTION_LEGS];
    /// Real index of each leg's medium; paraxial propagation uses LengthWorld / RefractiveIndex.
    float RefractiveIndex[LUDUS_WAVE_CONNECTION_LEGS];
    /// Bit k: the interface event that begins leg k reflects; otherwise it transmits.
    uint ReflectedEntryMask;
    uint LegCount;
    /// A distant source's chain (WaveConnectionChain::IsDistantSource in wave_connection.h): the first leg begins on
    /// the virtual source plane, the Gaussian mode's waist lies at the receiver, and the UTD operator takes a plane
    /// wave.
    bool IsDistantSource;
};
/// The one-leg chain of a straight connection, with its explicit axis and length.
WaveConnectionChain
MakeStraightWaveConnection(float3 sourceWorld, float3 receiverWorld, float3 directionWorld, float distanceWorld)
{
    WaveConnectionChain chain = (WaveConnectionChain)0;
    chain.BeginWorld[0] = sourceWorld;
    chain.EndWorld[0] = receiverWorld;
    chain.DirectionWorld[0] = directionWorld;
    chain.LengthWorld[0] = distanceWorld;
    chain.RefractiveIndex[0] = 1;
    chain.LegCount = 1;
    return chain;
}
/// Append the leg from beginWorld to endWorld. False, leaving the chain unchanged, when it is full, the endpoints
/// coincide or are not finite, or refractiveIndex is not finite and positive.
bool TryAppendWaveConnectionLeg(inout WaveConnectionChain inoutChain,
                                float3 beginWorld,
                                float3 endWorld,
                                float refractiveIndex,
                                bool isReflectedEntry)
{
    float3 deltaWorld = endWorld - beginWorld;
    float lengthWorld = length(deltaWorld);
    if (inoutChain.LegCount >= LUDUS_WAVE_CONNECTION_LEGS || IsFiniteBits(beginWorld) == false ||
        IsFiniteBits(endWorld) == false || IsFiniteBits(lengthWorld) == false || lengthWorld <= 0 ||
        IsFiniteBits(refractiveIndex) == false || refractiveIndex <= 0)
        return false;
    uint leg = inoutChain.LegCount;
    inoutChain.BeginWorld[leg] = beginWorld;
    inoutChain.EndWorld[leg] = endWorld;
    inoutChain.DirectionWorld[leg] = deltaWorld / lengthWorld;
    inoutChain.LengthWorld[leg] = lengthWorld;
    inoutChain.RefractiveIndex[leg] = refractiveIndex;
    if (isReflectedEntry == true)
        inoutChain.ReflectedEntryMask |= 1u << leg;
    inoutChain.LegCount = leg + 1;
    return true;
}
/// Distance from originWorld, against unit towardLightWorld, to a distant source's virtual source plane
/// (TryMakeDistantWaveSourceDistance in wave_connection.cpp): beyond the root bounds' sphere by four endpoint escapes,
/// and at least LUDUS_WAVE_DISTANT_SOURCE_MIN_WAVELENGTHS wavelengths. False for root bounds or a distance that is not
/// finite.
bool TryMakeDistantWaveSourceDistance(SceneContext scene,
                                      float3 originWorld,
                                      float3 towardLightWorld,
                                      float wavelengthWorld,
                                      out float outDistanceWorld)
{
    float minimumWorld = LUDUS_WAVE_DISTANT_SOURCE_MIN_WAVELENGTHS * wavelengthWorld;
    outDistanceWorld = minimumWorld;
    if (GetGeometryHierarchyNodeCount(scene) == 0)
        return IsFiniteBits(minimumWorld);
    GeometryHierarchyNode root = GetGeometryHierarchyNode(scene, 0);
    float3 centreWorld = (root.MinimumWorld + root.MaximumWorld) * 0.5;
    float radiusWorld = length(root.MaximumWorld - centreWorld);
    if (root.IsValid == false || IsFiniteBits(centreWorld) == false || IsFiniteBits(radiusWorld) == false)
        return false;
    // Every triangle lies beyond the tangent plane of the bounding sphere across the light's direction.
    float sphereDepthWorld = max(0.0, dot(centreWorld - originWorld, towardLightWorld) + radiusWorld);
    float largestWorld = max(abs(originWorld.x), max(abs(originWorld.y), abs(originWorld.z)));
    float escapeWorld = max(LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld,
                            LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * (largestWorld + sphereDepthWorld));
    float distanceWorld = max(minimumWorld, sphereDepthWorld + LUDUS_WAVE_DISTANT_SOURCE_MARGIN_ESCAPES * escapeWorld);
    if (IsFiniteBits(distanceWorld) == false)
        return false;
    outDistanceWorld = distanceWorld;
    return true;
}
/// The one-leg chain of a distant source in the unit direction towardLightWorld to receiverWorld, from its virtual
/// source plane. False when the plane distance or the source position is not finite.
bool TryMakeDistantWaveConnection(SceneContext scene,
                                  float3 receiverWorld,
                                  float3 towardLightWorld,
                                  float wavelengthWorld,
                                  out WaveConnectionChain outChain)
{
    float distanceWorld;
    bool isPlaced =
        TryMakeDistantWaveSourceDistance(scene, receiverWorld, towardLightWorld, wavelengthWorld, distanceWorld);
    float3 sourceWorld = receiverWorld + towardLightWorld * distanceWorld;
    outChain = MakeStraightWaveConnection(sourceWorld, receiverWorld, -towardLightWorld, distanceWorld);
    outChain.IsDistantSource = true;
    return isPlaced == true && IsFiniteBits(sourceWorld) == true && IsFiniteBits(towardLightWorld) == true;
}
/// First transverse axis of a straight connection along directionWorld.
float3 MakeWaveConnectionAxis(float3 directionWorld)
{
    float3 helperWorld =
        abs(directionWorld.y) < WAVE_CONNECTION_FRAME_HELPER_COSINE ? float3(0, 1, 0) : float3(1, 0, 0);
    return normalize(cross(helperWorld, directionWorld));
}
/// Angular standard deviation in radians, per transverse axis, of a distant source of declared coherence width
/// coherenceWidthWorld at referenceWavelengthWorld (ComputeDistantCoherenceDeviation in wave_connection.cpp): zero for
/// a zero width.
float ComputeDistantCoherenceDeviation(float coherenceWidthWorld, float referenceWavelengthWorld)
{
    return coherenceWidthWorld > 0 ? referenceWavelengthWorld / (2 * PI * coherenceWidthWorld) : 0;
}
/// One direction of a distant source's Gaussian Schell-model ensemble (SampleDistantCoherenceDirection in
/// wave_connection.cpp, which cites the model): the unit towardLightWorld tilted along MakeWaveConnectionAxis and its
/// complement by deviationRadians times two Box-Muller normal deviates of the unit draws in `sample`.
float3 SampleDistantCoherenceDirection(float3 towardLightWorld, float deviationRadians, float2 sample)
{
    if (deviationRadians <= 0)
        return towardLightWorld;
    float3 axisXWorld = MakeWaveConnectionAxis(towardLightWorld);
    float3 axisYWorld = cross(towardLightWorld, axisXWorld);
    float radius = deviationRadians * sqrt(-2 * log(1 - sample.x));
    float angle = 2 * PI * sample.y;
    return normalize(towardLightWorld + axisXWorld * (radius * cos(angle)) + axisYWorld * (radius * sin(angle)));
}
/// Carry a leg's transverse frame across the interface event into the next leg, as TryMakeWaveConnectionFrames does:
/// a reflection mirrors it about the interface normal (the difference of the directions) and reverses its handedness,
/// a transmission rotates it with the direction. False for a reflection that does not turn the direction or a
/// transmission that reverses it.
bool TryCarryWaveConnectionFrame(float3 incidentWorld,
                                 float3 outgoingWorld,
                                 bool isReflected,
                                 inout float3 inoutAxisXWorld,
                                 inout float inoutHandedness)
{
    float3 axisWorld = inoutAxisXWorld;
    if (isReflected == true)
    {
        float3 normalWorld = incidentWorld - outgoingWorld;
        float normalLength = length(normalWorld);
        if (normalLength <= 0 || IsFiniteBits(normalLength) == false)
            return false;
        float3 unitNormalWorld = normalWorld / normalLength;
        axisWorld -= unitNormalWorld * (2 * dot(axisWorld, unitNormalWorld));
        inoutHandedness = -inoutHandedness;
    }
    else
    {
        float cosine = dot(incidentWorld, outgoingWorld);
        float3 rotationWorld = cross(incidentWorld, outgoingWorld);
        float sine = length(rotationWorld);
        if (cosine <= 0 || IsFiniteBits(cosine) == false || IsFiniteBits(sine) == false)
            return false;
        if (sine > 0)
        {
            float3 unitAxisWorld = rotationWorld / sine;
            axisWorld = axisWorld * cosine + cross(unitAxisWorld, axisWorld) * sine +
                        unitAxisWorld * (dot(unitAxisWorld, axisWorld) * (1 - cosine));
        }
    }
    axisWorld -= outgoingWorld * dot(axisWorld, outgoingWorld);
    float axisLength = length(axisWorld);
    if (axisLength <= 0 || IsFiniteBits(axisLength) == false)
        return false;
    inoutAxisXWorld = axisWorld / axisLength;
    return true;
}
/// Validate a chain and measure its reduced length (the sum of LengthWorld / RefractiveIndex), its geometric length
/// and its endpoint escape, as both relayed operators do.
WaveQuery MeasureWaveConnectionChain(WaveConnectionChain chain,
                                     float wavelengthWorld,
                                     out float outDistanceWorld,
                                     out float outEndpointEscapeWorld,
                                     out float outRoundoffWorld)
{
    outDistanceWorld = 0;
    outEndpointEscapeWorld = 0;
    outRoundoffWorld = 0;
    if (chain.LegCount == 0 || chain.LegCount > LUDUS_WAVE_CONNECTION_LEGS || IsFiniteBits(wavelengthWorld) == false ||
        wavelengthWorld < LUDUS_WAVE_CONNECTION_MIN_WAVELENGTH_WORLD)
        return WaveQuery::Invalid;
    float distanceWorld = 0;
    float geometricLengthWorld = 0;
    float coordinateMagnitudeWorld = 0;
    for (uint leg = 0; leg < chain.LegCount; ++leg)
    {
        float3 beginWorld = chain.BeginWorld[leg];
        float3 endWorld = chain.EndWorld[leg];
        float3 directionWorld = chain.DirectionWorld[leg];
        if (IsFiniteBits(beginWorld) == false || IsFiniteBits(endWorld) == false ||
            IsFiniteBits(directionWorld) == false || IsFiniteBits(chain.LengthWorld[leg]) == false ||
            chain.LengthWorld[leg] <= 0 || IsFiniteBits(chain.RefractiveIndex[leg]) == false ||
            chain.RefractiveIndex[leg] <= 0 ||
            abs(dot(directionWorld, directionWorld) - 1) > WAVE_CONNECTION_UNIT_TOLERANCE)
            return WaveQuery::Invalid;
        distanceWorld += chain.LengthWorld[leg] / chain.RefractiveIndex[leg];
        geometricLengthWorld += chain.LengthWorld[leg];
        coordinateMagnitudeWorld = max(coordinateMagnitudeWorld,
                                       max(max(abs(beginWorld.x), max(abs(beginWorld.y), abs(beginWorld.z))),
                                           max(abs(endWorld.x), max(abs(endWorld.y), abs(endWorld.z)))));
    }
    if (IsFiniteBits(distanceWorld) == false ||
        wavelengthWorld / distanceWorld > WAVE_CONNECTION_MAX_WAVELENGTH_TO_DISTANCE)
        return WaveQuery::Invalid;
    float coordinateScaleWorld = max(geometricLengthWorld, coordinateMagnitudeWorld);
    float endpointEscapeWorld = max(LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld,
                                    LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * coordinateScaleWorld);
    if (2 * endpointEscapeWorld >= distanceWorld)
        return WaveQuery::Invalid;
    outDistanceWorld = distanceWorld;
    outEndpointEscapeWorld = endpointEscapeWorld;
    outRoundoffWorld = LUDUS_WAVE_CONNECTION_ENDPOINT_ROUNDOFF_SCALE * coordinateScaleWorld;
    return WaveQuery::Ready;
}
/// Envelope cone of a connection's Gaussian mode (WaveEnvelope in wave_connection.h): footprint
/// LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * w0 at the source waist, w0 = sqrt(Sigma^2), growing by the same multiple of
/// the mode's far-field divergence w0 / L per metre of reduced depth.
struct WaveEnvelope
{
    float SourceRadiusWorld;
    float Slope;
};
WaveEnvelope MakeWaveEnvelope(float sigmaWorldSquared, float distanceWorld, bool isDistantSource)
{
    WaveEnvelope envelope;
    envelope.SourceRadiusWorld = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * sqrt(sigmaWorldSquared);
    envelope.Slope = envelope.SourceRadiusWorld / distanceWorld;
    if (isDistantSource == true)
    {
        // The waist at the receiver: the cylinder of the beam's widest radius, sqrt(2) * w0, on the source plane.
        envelope.SourceRadiusWorld *= sqrt(2.0);
        envelope.Slope = 0;
    }
    return envelope;
}
/// Envelope radius at reduced depth `depthWorld` from the source.
float ComputeWaveEnvelopeRadius(WaveEnvelope envelope, float depthWorld)
{
    return envelope.SourceRadiusWorld + envelope.Slope * depthWorld;
}
/// Envelope cone of the chain's leg `leg`, starting at reduced depth legStartReducedWorld, with zero clips
/// (MakeWaveLegEnvelopeCone in wave_connection.cpp): the slope per geometric metre is the envelope's over the index.
EllipticalCone MakeWaveLegEnvelopeCone(WaveEnvelope envelope,
                                       WaveConnectionChain chain,
                                       uint leg,
                                       float3 axisXWorld,
                                       float legStartReducedWorld)
{
    EllipticalCone cone = (EllipticalCone)0;
    cone.OriginWorld = chain.BeginWorld[leg];
    cone.DirectionWorld = chain.DirectionWorld[leg];
    cone.AxisXWorld = axisXWorld;
    cone.RadiusWorld = ComputeWaveEnvelopeRadius(envelope, legStartReducedWorld);
    cone.Slope = envelope.Slope / chain.RefractiveIndex[leg];
    cone.MinorToMajor = 1;
    return cone;
}
// Astigmatic relays: see WaveAstigmatism and the functions after MakeWaveLegEnvelopeCone in wave_connection.cpp for the
// declared mode and its attribution (Kogelnik and Li 1966; Arnaud and Kogelnik 1969). A transverse map is
// (xx, xy, yx, yy) by rows, and a symmetric matrix (xx, xy, yy).
float4 MultiplyWaveMaps(float4 first, float4 second)
{
    return float4(first.x * second.x + first.y * second.z,
                  first.x * second.y + first.y * second.w,
                  first.z * second.x + first.w * second.z,
                  first.z * second.y + first.w * second.w);
}
/// M S M^T.
float3 TransformWaveSymmetric(float4 map, float3 value)
{
    float2 first = float2(map.x * value.x + map.y * value.y, map.x * value.y + map.y * value.z);
    float2 second = float2(map.z * value.x + map.w * value.y, map.z * value.y + map.w * value.z);
    return float3(first.x * map.x + first.y * map.y,
                  first.x * map.z + first.y * map.w,
                  second.x * map.z + second.y * map.w);
}
/// M^-1 M^-T.
float3 ComputeWaveInverseGram(float4 map)
{
    float determinant = map.x * map.w - map.y * map.z;
    return float3(map.w * map.w + map.y * map.y, -(map.w * map.z + map.y * map.x), map.z * map.z + map.x * map.x) /
           (determinant * determinant);
}
float ComputeWaveSymmetricDeterminant(float3 value)
{
    return value.x * value.z - value.y * value.y;
}
float3 InvertWaveSymmetric(float3 value)
{
    return float3(value.z, -value.y, value.x) / ComputeWaveSymmetricDeterminant(value);
}
/// a^T value b.
float EvaluateWaveBilinear(float3 value, float2 first, float2 second)
{
    return first.x * (value.x * second.x + value.y * second.y) + first.y * (value.y * second.x + value.z * second.y);
}
/// The paraxial astigmatism carried along a chain (WaveAstigmatism in wave_connection.h).
struct WaveAstigmatism
{
    /// M: the first leg's transverse coordinates to the current leg's carried coordinates.
    float4 SourceToLeg;
    /// D at the start of the current leg, in the first leg's coordinates.
    float3 DistanceWorld;
    bool IsAstigmatic;
};
WaveAstigmatism MakeStigmaticWaveAstigmatism()
{
    WaveAstigmatism astigmatism;
    astigmatism.SourceToLeg = float4(1, 0, 0, 1);
    astigmatism.DistanceWorld = float3(0);
    astigmatism.IsAstigmatic = false;
    return astigmatism;
}
/// Apply the interface event that begins leg `leg` (at least 1) in the previous leg's carried frame (its axisXWorld and
/// handedness), as EnterWaveAstigmaticLeg does: the plane-of-incidence magnification cos(theta_t) / cos(theta_i).
void EnterWaveAstigmaticLeg(WaveConnectionChain chain,
                            uint leg,
                            float3 axisXWorld,
                            float handedness,
                            inout WaveAstigmatism inoutAstigmatism)
{
    float incidentIndex = chain.RefractiveIndex[leg - 1];
    float outgoingIndex = chain.RefractiveIndex[leg];
    if ((chain.ReflectedEntryMask & (1u << leg)) != 0 || incidentIndex == outgoingIndex)
        return;
    float3 incidentWorld = chain.DirectionWorld[leg - 1];
    float3 outgoingWorld = chain.DirectionWorld[leg];
    float3 rotationWorld = cross(incidentWorld, outgoingWorld);
    if (dot(rotationWorld, rotationWorld) <= 0)
        return;
    // Snell's law in vector form: n1 d1 - n2 d2 lies along the interface normal.
    float3 normalWorld = incidentWorld * incidentIndex - outgoingWorld * outgoingIndex;
    float normalLength = length(normalWorld);
    if (normalLength <= 0 || IsFiniteBits(normalLength) == false)
        return;
    float3 unitNormalWorld = normalWorld / normalLength;
    float incidentCosine = abs(dot(incidentWorld, unitNormalWorld));
    float outgoingCosine = abs(dot(outgoingWorld, unitNormalWorld));
    float3 tangentialWorld = unitNormalWorld - incidentWorld * dot(unitNormalWorld, incidentWorld);
    float tangentialLength = length(tangentialWorld);
    if (incidentCosine <= 0 || tangentialLength <= 0 || IsFiniteBits(tangentialLength) == false)
        return;
    float stretch = outgoingCosine / incidentCosine - 1;
    float2 tangent =
        float2(dot(tangentialWorld, axisXWorld), handedness * dot(tangentialWorld, cross(incidentWorld, axisXWorld))) /
        tangentialLength;
    float shear = stretch * tangent.x * tangent.y;
    float4 interfaceMap =
        float4(1 + stretch * tangent.x * tangent.x, shear, shear, 1 + stretch * tangent.y * tangent.y);
    inoutAstigmatism.SourceToLeg = MultiplyWaveMaps(interfaceMap, inoutAstigmatism.SourceToLeg);
    inoutAstigmatism.IsAstigmatic = true;
}
/// Advance over a leg of reduced length reducedLengthWorld: D += reducedLengthWorld M^-1 M^-T.
void AdvanceWaveAstigmatism(float reducedLengthWorld, inout WaveAstigmatism inoutAstigmatism)
{
    if (inoutAstigmatism.IsAstigmatic == false)
    {
        inoutAstigmatism.DistanceWorld.xz += reducedLengthWorld;
        return;
    }
    inoutAstigmatism.DistanceWorld += ComputeWaveInverseGram(inoutAstigmatism.SourceToLeg) * reducedLengthWorld;
}
/// D(s) at reduced depth reducedDepthWorld inside the leg that legStart begins at legStartReducedWorld.
float3 ComputeWaveAstigmaticDistance(WaveAstigmatism legStart, float legStartReducedWorld, float reducedDepthWorld)
{
    return legStart.DistanceWorld +
           ComputeWaveInverseGram(legStart.SourceToLeg) * (reducedDepthWorld - legStartReducedWorld);
}
/// The astigmatism of the whole chain: D at its receiver and whether any interface is anamorphic. A chain whose frame
/// cannot be carried is left to the operators, which reject it.
WaveAstigmatism MeasureWaveAstigmatism(WaveConnectionChain chain)
{
    WaveAstigmatism astigmatism = MakeStigmaticWaveAstigmatism();
    float3 axisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0]);
    float handedness = 1;
    for (uint leg = 0; leg < chain.LegCount; ++leg)
    {
        if (leg > 0)
        {
            EnterWaveAstigmaticLeg(chain, leg, axisXWorld, handedness, astigmatism);
            if (TryCarryWaveConnectionFrame(chain.DirectionWorld[leg - 1],
                                            chain.DirectionWorld[leg],
                                            (chain.ReflectedEntryMask & (1u << leg)) != 0,
                                            axisXWorld,
                                            handedness) == false)
                break;
        }
        AdvanceWaveAstigmatism(chain.LengthWorld[leg] / chain.RefractiveIndex[leg], astigmatism);
    }
    return astigmatism;
}
/// One leg's astigmatism in its frame basis, in virtual metres (WaveLegAstigmatism in wave_connection.h).
struct WaveLegAstigmatism
{
    float3 SourceWorld;
    float3 ReceiverWorld;
    bool IsAstigmatic;
};
WaveLegAstigmatism MakeWaveLegAstigmatism(WaveAstigmatism legStart,
                                          WaveAstigmatism total,
                                          float refractiveIndex,
                                          float handedness,
                                          float2 depthsReducedWorld)
{
    WaveLegAstigmatism astigmatism = (WaveLegAstigmatism)0;
    if (total.IsAstigmatic == false)
        return astigmatism;
    float3 crossBasis = float3(1, handedness, 1);
    float3 sourceDepth = TransformWaveSymmetric(legStart.SourceToLeg, legStart.DistanceWorld) * crossBasis;
    float3 totalDepth = TransformWaveSymmetric(legStart.SourceToLeg, total.DistanceWorld) * crossBasis;
    astigmatism.SourceWorld = (sourceDepth - float3(depthsReducedWorld.x, 0, depthsReducedWorld.x)) * refractiveIndex;
    astigmatism.ReceiverWorld = (totalDepth - float3(depthsReducedWorld.y, 0, depthsReducedWorld.y)) * refractiveIndex -
                                astigmatism.SourceWorld;
    astigmatism.IsAstigmatic = true;
    return astigmatism;
}
/// An ellipse enclosing the Minkowski sum of two ellipses (EncloseWaveEllipseSum in wave_connection.cpp).
float3 EncloseWaveEllipseSum(float3 first, float3 second)
{
    float secondTrace = second.x + second.z;
    if (secondTrace <= 0)
        return first;
    float ratio = sqrt(secondTrace / (first.x + first.z));
    return first * (1 + ratio) + second * (1 + 1 / ratio);
}
/// The envelope cone of an astigmatic leg (MakeWaveAstigmaticLegEnvelopeCone in wave_connection.cpp), with zero clips.
/// depthsReducedWorld holds the leg's start and the chain's length in reduced metres; wavenumber is the vacuum one.
EllipticalCone MakeWaveAstigmaticLegEnvelopeCone(WaveConnectionChain chain,
                                                 uint leg,
                                                 float3 axisXWorld,
                                                 WaveLegAstigmatism astigmatism,
                                                 float2 depthsReducedWorld,
                                                 float wavenumber)
{
    float refractiveIndex = chain.RefractiveIndex[leg];
    float virtualWavenumber = refractiveIndex * wavenumber;
    float virtualDistanceWorld = refractiveIndex * depthsReducedWorld.y;
    float3 waist =
        astigmatism.SourceWorld + astigmatism.ReceiverWorld + float3(virtualDistanceWorld, 0, virtualDistanceWorld);
    float deviationsSquared = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS;
    float3 footprint = waist * (deviationsSquared / virtualWavenumber);
    float3 inverseWaist = InvertWaveSymmetric(waist);
    float startWorld = refractiveIndex * depthsReducedWorld.x;
    float endWorld = startWorld + chain.LengthWorld[leg];
    float3 nearEllipse = footprint * 2;
    float3 farEllipse = nearEllipse;
    if (chain.IsDistantSource == false)
    {
        float3 nearSpread = astigmatism.SourceWorld + float3(startWorld, 0, startWorld);
        float3 farSpread = astigmatism.SourceWorld + float3(endWorld, 0, endWorld);
        float growthScale = deviationsSquared / virtualWavenumber;
        nearEllipse = EncloseWaveEllipseSum(footprint,
                                            TransformWaveSymmetric(float4(nearSpread.xy, nearSpread.yz), inverseWaist) *
                                                growthScale);
        farEllipse = EncloseWaveEllipseSum(footprint,
                                           TransformWaveSymmetric(float4(farSpread.xy, farSpread.yz), inverseWaist) *
                                               growthScale);
    }
    float farDeterminant = ComputeWaveSymmetricDeterminant(farEllipse);
    float mixed = farEllipse.x * nearEllipse.z + farEllipse.z * nearEllipse.x - 2 * farEllipse.y * nearEllipse.y;
    float discriminant = max(0.0, mixed * mixed - 4 * farDeterminant * ComputeWaveSymmetricDeterminant(nearEllipse));
    float nearScale = sqrt((mixed + sqrt(discriminant)) / (2 * farDeterminant));
    float mean = (farEllipse.x + farEllipse.z) * 0.5;
    float halfDifference = (farEllipse.x - farEllipse.z) * 0.5;
    float radius = sqrt(halfDifference * halfDifference + farEllipse.y * farEllipse.y);
    // Twice the major axis's angle (DecomposeWaveSymmetric in wave_connection.cpp). Metal's atan2 returns NaN for
    // atan2(0, 0), the isotropic ellipse of a leg the interfaces barely turned (issue #2954), and -pi/2 for
    // atan2(1, -0); the zero denominator is resolved without it.
    float doubledAngle = halfDifference == 0 ? (farEllipse.y > 0 ? 0.5 * PI : (farEllipse.y < 0 ? -0.5 * PI : 0))
                                             : atan2(farEllipse.y, halfDifference);
    float angle = doubledAngle * 0.5;
    float majorWorld = sqrt(mean + radius);
    EllipticalCone cone = (EllipticalCone)0;
    cone.OriginWorld = chain.BeginWorld[leg];
    cone.DirectionWorld = chain.DirectionWorld[leg];
    cone.AxisXWorld = axisXWorld * cos(angle) + cross(chain.DirectionWorld[leg], axisXWorld) * sin(angle);
    cone.RadiusWorld = majorWorld * nearScale;
    cone.Slope = nearScale < 1 ? majorWorld * (1 - nearScale) / chain.LengthWorld[leg] : 0;
    cone.MinorToMajor =
        min(1.0, max(LUDUS_WAVE_CONNECTION_MIN_MINOR_TO_MAJOR, sqrt(max(0.0, (mean - radius) / (mean + radius)))));
    return cone;
}
/// Coherent angular-spectrum connection relayed through the chain's interface events (EvaluateWaveChainConnection in
/// wave_connection.cpp): field / unoccluded field of the same chain. Failure preserves the output.
[noinline] WaveQuery EvaluateWaveChainConnection(SceneContext scene,
                                                 WaveConnectionChain chain,
                                                 float wavelengthWorld,
                                                 inout float2 inoutField)
{
    float distanceWorld;
    float endpointEscapeWorld;
    float roundoffWorld;
    WaveQuery measured =
        MeasureWaveConnectionChain(chain, wavelengthWorld, distanceWorld, endpointEscapeWorld, roundoffWorld);
    if (measured != WaveQuery::Ready)
        return measured;
    float wavenumber = 2 * PI / wavelengthWorld;
    float sigmaWorldSquared = distanceWorld / wavenumber;
    WaveEnvelope envelope = MakeWaveEnvelope(sigmaWorldSquared, distanceWorld, chain.IsDistantSource);
    // The beam at reduced depth z has the parameter Sigma^2 + i (z - waist) / k; a distant source's waist is at the
    // receiver.
    float waistDepthWorld = chain.IsDistantSource == true ? distanceWorld : 0;
    // The periodic lattice holds the mode where it is widest, at the receiver (a distant source's, on its source
    // plane): sqrt(2) * w0 per amplitude radius.
    float halfWidthWorld = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * sqrt(2 * sigmaWorldSquared);
    // An astigmatic chain's lattice holds the bounding box of sqrt(2) times its waist ellipse D(L) / k per axis.
    WaveAstigmatism total = MeasureWaveAstigmatism(chain);
    bool isAstigmatic = total.IsAstigmatic;
    float2 halfWidthsWorld = float2(halfWidthWorld);
    if (isAstigmatic == true)
        halfWidthsWorld = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * sqrt(2 * total.DistanceWorld.xz / wavenumber);
    WaveAstigmatism walker = MakeStigmaticWaveAstigmatism();
    float3 fieldDistanceMatrixWorld = float3(0);
    float3 axisXWorld = MakeWaveConnectionAxis(chain.DirectionWorld[0]);
    float handedness = 1;
    WaveConnectionGrid grid;
    bool hasField = false;
    float fieldDistanceWorld = 0;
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
        float legStartReducedWorld = legStartWorld;
        legStartWorld += legLengthWorld / refractiveIndex;
        WaveAstigmatism legStart = walker;
        AdvanceWaveAstigmatism(legLengthWorld / refractiveIndex, walker);
        // Inside both endpoint escapes: no interaction region is resolvable on this leg.
        if (2 * endpointEscapeWorld >= legLengthWorld)
            continue;
        float2 depthsReducedWorld = float2(legStartReducedWorld, distanceWorld);
        EllipticalCone cone =
            isAstigmatic == true
                ? MakeWaveAstigmaticLegEnvelopeCone(
                      chain,
                      leg,
                      axisXWorld,
                      MakeWaveLegAstigmatism(legStart, total, refractiveIndex, handedness, depthsReducedWorld),
                      depthsReducedWorld,
                      wavenumber)
                : MakeWaveLegEnvelopeCone(envelope, chain, leg, axisXWorld, legStartReducedWorld);
        cone.NearWorld = endpointEscapeWorld;
        cone.FarWorld = legLengthWorld - cone.NearWorld;
        float sourceEscapeWorld;
        bool isBlocked;
        bool isEntirelyBallistic;
        WaveQuery escapeStatus =
            EscapeWaveOrigin(scene, cone, wavelengthWorld, true, sourceEscapeWorld, isBlocked, isEntirelyBallistic);
        if (escapeStatus != WaveQuery::Ready)
            return escapeStatus;
        if (isBlocked == true)
        {
            inoutField = float2(0);
            return WaveQuery::Ready;
        }
        if (isEntirelyBallistic == true)
            continue;
        // The cone narrows towards the source: the receiver's probe uses a cylinder of the leg's far radius.
        EllipticalCone reverse = cone;
        reverse.OriginWorld = chain.EndWorld[leg];
        reverse.DirectionWorld = -chain.DirectionWorld[leg];
        reverse.RadiusWorld = cone.RadiusWorld + cone.Slope * legLengthWorld;
        reverse.Slope = 0;
        float receiverEscapeWorld;
        escapeStatus = EscapeWaveOrigin(scene,
                                        reverse,
                                        wavelengthWorld,
                                        true,
                                        receiverEscapeWorld,
                                        isBlocked,
                                        isEntirelyBallistic);
        if (escapeStatus != WaveQuery::Ready)
            return escapeStatus;
        if (isBlocked == true)
        {
            inoutField = float2(0);
            return WaveQuery::Ready;
        }
        if (isEntirelyBallistic == true)
            continue;
        cone.NearWorld = sourceEscapeWorld;
        cone.FarWorld = max(cone.NearWorld, legLengthWorld - receiverEscapeWorld);
        for (; interaction < LUDUS_WAVE_CONNECTION_REGIONS; ++interaction)
        {
            WaveInteractionRegion region = (WaveInteractionRegion)0;
            WaveQuery status =
                cone.NearWorld < cone.FarWorld ? FindWaveInteractionRegion(scene, cone, region) : WaveQuery::Ready;
            if (status != WaveQuery::Ready)
                return status;
            if (region.TriangleCount == 0)
                break;
            // Coverage is projected in the leg's frame; an elliptical cone's major axis need not be its first axis.
            region.Frustum.AxisXWorld = axisXWorld;
            float screenDistanceWorld = region.Frustum.NearWorld * 0.5 + region.Frustum.FarWorld * 0.5;
            if (chain.LegCount > 1)
            {
                // Project onto the midpoint of the region's slab in reduced depth, as the unfolded connection would.
                float nearReducedWorld = legStartReducedWorld + region.Frustum.NearWorld / refractiveIndex;
                float nearRadiusWorld = isAstigmatic == true ? cone.RadiusWorld + cone.Slope * region.Frustum.NearWorld
                                                             : ComputeWaveEnvelopeRadius(envelope, nearReducedWorld);
                float farReducedWorld =
                    max(nearReducedWorld,
                        min(distanceWorld - endpointEscapeWorld, nearReducedWorld + 2 * nearRadiusWorld));
                screenDistanceWorld = nearReducedWorld * 0.5 + farReducedWorld * 0.5;
            }
            // The screen's matrix reduced distance D(s), and an astigmatic beam there: sqrt(det W0 / det(W0 + i B))
            // exp(-k x^T (W0 + i B)^-1 x / 2) with W0 = D(L) and B = D(s) - W.
            float3 screenMatrixWorld = float3(0);
            float2 beamInverseXX = float2(0);
            float2 beamInverseXY = float2(0);
            float2 beamInverseYY = float2(0);
            float2 beamNormalization = float2(0);
            if (isAstigmatic == true)
            {
                screenMatrixWorld = ComputeWaveAstigmaticDistance(legStart, legStartReducedWorld, screenDistanceWorld);
                if (hasField == false)
                {
                    float3 waist = total.DistanceWorld;
                    float3 depth = chain.IsDistantSource == true ? screenMatrixWorld - waist : screenMatrixWorld;
                    float2 determinant = MultiplyWaveField(float2(waist.x, depth.x), float2(waist.z, depth.z)) -
                                         MultiplyWaveField(float2(waist.y, depth.y), float2(waist.y, depth.y));
                    float2 scale = DivideWaveField(float2(wavenumber, 0), determinant);
                    beamInverseXX = MultiplyWaveField(float2(waist.z, depth.z), scale);
                    beamInverseXY = -MultiplyWaveField(float2(waist.y, depth.y), scale);
                    beamInverseYY = MultiplyWaveField(float2(waist.x, depth.x), scale);
                    beamNormalization = ComputeWaveFieldSquareRoot(
                        DivideWaveField(float2(ComputeWaveSymmetricDeterminant(waist), 0), determinant));
                }
            }
            float transmission[LUDUS_WAVE_CONNECTION_CELLS];
            uint blockedCount = 0;
            for (uint y = 0; y < LUDUS_WAVE_CONNECTION_AXIS; ++y)
            {
                for (uint x = 0; x < LUDUS_WAVE_CONNECTION_AXIS; ++x)
                {
                    float positionXWorld = (2 * float(x) / LUDUS_WAVE_CONNECTION_AXIS - 1) * halfWidthsWorld.x;
                    float positionYWorld = (2 * float(y) / LUDUS_WAVE_CONNECTION_AXIS - 1) * halfWidthsWorld.y;
                    uint cell = y * LUDUS_WAVE_CONNECTION_AXIS + x;
                    uint coveredSamples = 0;
                    float cellWidthWorld = 2 * halfWidthsWorld.x / LUDUS_WAVE_CONNECTION_AXIS;
                    float cellHeightWorld = 2 * halfWidthsWorld.y / LUDUS_WAVE_CONNECTION_AXIS;
                    for (uint sampleY = 0; sampleY < LUDUS_WAVE_CONNECTION_MASK_AXIS; ++sampleY)
                    {
                        for (uint sampleX = 0; sampleX < LUDUS_WAVE_CONNECTION_MASK_AXIS; ++sampleX)
                        {
                            float offsetXWorld =
                                ((float(sampleX) + 0.5) / LUDUS_WAVE_CONNECTION_MASK_AXIS - 0.5) * cellWidthWorld;
                            float offsetYWorld =
                                ((float(sampleY) + 0.5) / LUDUS_WAVE_CONNECTION_MASK_AXIS - 0.5) * cellHeightWorld;
                            // The leg's carried coordinates of a lattice point are M g; a mirrored leg's frame has the
                            // opposite handedness, so its second coordinate changes sign.
                            float2 legPlaneWorld = float2(positionXWorld + offsetXWorld, positionYWorld + offsetYWorld);
                            if (isAstigmatic == true)
                                legPlaneWorld = float2(dot(legStart.SourceToLeg.xy, legPlaneWorld),
                                                       dot(legStart.SourceToLeg.zw, legPlaneWorld));
                            coveredSamples +=
                                IsWavePointBlocked(scene,
                                                   region,
                                                   float2(legPlaneWorld.x, legPlaneWorld.y * handedness)) == true
                                    ? 1
                                    : 0;
                        }
                    }
                    transmission[cell] = 1 - float(coveredSamples) / LUDUS_WAVE_CONNECTION_MASK_SAMPLES;
                    blockedCount += coveredSamples;
                    if (hasField == false && isAstigmatic == true)
                    {
                        float2 exponent = beamInverseXX * (positionXWorld * positionXWorld) +
                                          beamInverseXY * (2 * positionXWorld * positionYWorld) +
                                          beamInverseYY * (positionYWorld * positionYWorld);
                        grid.Values[cell] = exp(-exponent.x * 0.5) *
                                            MultiplyWaveField(beamNormalization, MakeWavePhase(-exponent.y * 0.5));
                    }
                    else if (hasField == false)
                        grid.Values[cell] =
                            EvaluateWaveGaussian(positionXWorld * positionXWorld + positionYWorld * positionYWorld,
                                                 screenDistanceWorld - waistDepthWorld,
                                                 sigmaWorldSquared,
                                                 wavenumber);
                }
            }
            if (blockedCount == LUDUS_WAVE_CONNECTION_CELLS * LUDUS_WAVE_CONNECTION_MASK_SAMPLES)
            {
                inoutField = float2(0);
                return WaveQuery::Ready;
            }
            if (blockedCount > 0)
            {
                if (hasField == true)
                    PropagateWaveGrid(grid,
                                      screenDistanceWorld - fieldDistanceWorld,
                                      wavelengthWorld,
                                      halfWidthsWorld,
                                      screenMatrixWorld - fieldDistanceMatrixWorld,
                                      isAstigmatic);
                for (uint cell = 0; cell < LUDUS_WAVE_CONNECTION_CELLS; ++cell)
                {
                    grid.Values[cell] *= transmission[cell];
                }
                hasField = true;
                fieldDistanceWorld = screenDistanceWorld;
                fieldDistanceMatrixWorld = screenMatrixWorld;
            }
            float nextNearWorld = asfloat(asuint(region.Frustum.FarWorld) + 1);
            cone.NearWorld = min(cone.FarWorld, nextNearWorld);
            if (cone.FarWorld - cone.NearWorld > LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * wavelengthWorld)
            {
                EllipticalCone escape = cone;
                escape.OriginWorld = chain.BeginWorld[leg] + chain.DirectionWorld[leg] * cone.NearWorld;
                escape.RadiusWorld = cone.RadiusWorld + cone.Slope * cone.NearWorld;
                escape.FarWorld = cone.FarWorld - cone.NearWorld;
                escape.NearWorld = min(escape.FarWorld, endpointEscapeWorld);
                float escapedWorld;
                WaveQuery escaped = EscapeWaveOrigin(scene,
                                                     escape,
                                                     wavelengthWorld,
                                                     true,
                                                     escapedWorld,
                                                     isBlocked,
                                                     isEntirelyBallistic);
                if (escaped != WaveQuery::Ready)
                    return escaped;
                if (isBlocked == true)
                {
                    inoutField = float2(0);
                    return WaveQuery::Ready;
                }
                cone.NearWorld =
                    isEntirelyBallistic == true ? cone.FarWorld : min(cone.FarWorld, cone.NearWorld + escapedWorld);
            }
        }
        if (interaction == LUDUS_WAVE_CONNECTION_REGIONS)
            return WaveQuery::PropagationCapacity;
        // The empty region that ended this leg used one step, as it does for a one-leg connection.
        ++interaction;
    }
    if (hasField == false)
    {
        inoutField = float2(1, 0);
        return WaveQuery::Ready;
    }
    PropagateWaveGrid(grid,
                      distanceWorld - fieldDistanceWorld,
                      wavelengthWorld,
                      halfWidthsWorld,
                      total.DistanceWorld - fieldDistanceMatrixWorld,
                      isAstigmatic);
    // The unobstructed astigmatic mode at the receiver equals the stigmatic one there, because Sigma0 = D(L) / k.
    float2 field =
        grid.Values[(LUDUS_WAVE_CONNECTION_AXIS / 2) * LUDUS_WAVE_CONNECTION_AXIS + LUDUS_WAVE_CONNECTION_AXIS / 2];
    float2 normalization = EvaluateWaveGaussian(0, distanceWorld - waistDepthWorld, sigmaWorldSquared, wavenumber);
    float2 result =
        MultiplyWaveField(field, float2(normalization.x, -normalization.y)) / dot(normalization, normalization);
    if (IsFiniteBits(result.x) == false || IsFiniteBits(result.y) == false)
        return WaveQuery::Invalid;
    inoutField = result;
    return WaveQuery::Ready;
}
/// Field / unoccluded Gaussian field. Failure preserves the output and reports invalid input/capacity.
WaveQuery EvaluateWaveConnectionToReceiver(SceneContext scene,
                                           float3 sourceWorld,
                                           float3 receiverWorld,
                                           float3 directionWorld,
                                           float distanceWorld,
                                           float wavelengthWorld,
                                           inout float2 inoutField)
{
    return EvaluateWaveChainConnection(
        scene,
        MakeStraightWaveConnection(sourceWorld, receiverWorld, directionWorld, distanceWorld),
        wavelengthWorld,
        inoutField);
}

WaveQuery EvaluateWaveConnection(SceneContext scene,
                                 float3 sourceWorld,
                                 float3 directionWorld,
                                 float distanceWorld,
                                 float wavelengthWorld,
                                 inout float2 inoutField)
{
    return EvaluateWaveConnectionToReceiver(scene,
                                            sourceWorld,
                                            sourceWorld + directionWorld * distanceWorld,
                                            directionWorld,
                                            distanceWorld,
                                            wavelengthWorld,
                                            inoutField);
}
#include "wave_edge_diffraction.slang"
