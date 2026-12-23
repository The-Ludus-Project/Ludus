#pragma once
#include "double_float.slang"
#include "wave_field.slang"
// One edge's UTD field and the coherent light connection that adds it to the direct field, without scene queries; the
// scene UTD operator in wave_edge_diffraction.slang builds on them. See wave_edge_diffraction.cpp for the declared
// field, attribution (Steinberg and Pharr 2026, Section 5.2.2; Kouyoumjian and Pathak 1974; Keller 1962) and limits.
// The includer provides PI and IsFiniteBits, as scene_shader.slang does.
static const float WAVE_UTD_EIGHTH_TURN = 0.25 * PI;
static const float WAVE_UTD_SINC_SECOND_TERM = 1.0 / 6;
static const uint WAVE_UTD_TRIANGLE_CORNERS = 3;
static const uint WAVE_UTD_NO_CORNER = WAVE_UTD_TRIANGLE_CORNERS;
/// 0 + 1 + 2: subtracting two corner indices from it gives the third.
static const uint WAVE_UTD_CORNER_INDEX_SUM = 3;
/// One face is a thin half-plane; two faces bound a wedge.
static const uint WAVE_UTD_MAX_EDGE_FACES = LUDUS_WAVE_UTD_MAX_EDGE_FACES;
static const uint WAVE_UTD_NO_TRIANGLE = 0xffffffff;

float EvaluateWaveSinc(float value)
{
    return abs(value) < LUDUS_WAVE_UTD_SINC_LIMIT ? 1 - value * value * WAVE_UTD_SINC_SECOND_TERM : sin(value) / value;
}
/// Angle in [0, 2 pi) rotating the unit `reference` to the unit `direction` about the unit `axis`. A quarter turn,
/// whose cosine is exactly zero, is resolved without atan2: Metal returns -pi/2 for atan2(1, -0), and the axis-aligned
/// plane waves of distant sources produce that negative zero.
float MeasureWaveAngleAbout(float3 axis, float3 reference, float3 direction)
{
    float sine = dot(cross(reference, direction), axis);
    float cosine = dot(reference, direction);
    float angle = cosine == 0 ? (sine < 0 ? -0.5 * PI : (sine > 0 ? 0.5 * PI : 0)) : atan2(sine, cosine);
    return angle < 0 ? angle + 2 * PI : angle;
}
/// G(X) = F(X) / sqrt(X) of Kouyoumjian and Pathak's transition function, for X >= 0.
float2 EvaluateUtdTransitionRatio(float argument)
{
    float root = sqrt(argument);
    if (argument < LUDUS_WAVE_UTD_SERIES_LIMIT)
    {
        float2 sum = float2(0);
        float2 rotation = float2(1, 0);
        float magnitude = root;
        for (uint term = 0; term < LUDUS_WAVE_UTD_SERIES_TERMS; ++term)
        {
            sum += rotation * (magnitude / float(2 * term + 1));
            rotation = float2(rotation.y, -rotation.x);
            magnitude *= argument / float(term + 1);
        }
        float halfRootPi = sqrt(PI) * 0.5;
        float2 tail = float2(halfRootPi * cos(WAVE_UTD_EIGHTH_TURN), -halfRootPi * sin(WAVE_UTD_EIGHTH_TURN)) - sum;
        float2 rotated = MultiplyWaveField(MakeWavePhase(argument), tail);
        return float2(-2 * rotated.y, 2 * rotated.x);
    }
    float2 rotation = MakeWavePhase(WAVE_UTD_EIGHTH_TURN);
    float2 z = rotation * root;
    float2 denominator = z;
    for (uint level = LUDUS_WAVE_UTD_FRACTION_DEPTH; level > 0; --level)
        denominator = z + DivideWaveField(float2(float(level) * 0.5, 0), denominator);
    return DivideWaveField(rotation, denominator);
}
/// Denominators of the Taylor series of the slope's cotangent factor (EvaluateIncidentTerm in the CPU oracle).
static const float WAVE_UTD_SLOPE_LINEAR_INDEX_DIVISOR = 12;
static const float WAVE_UTD_SLOPE_LINEAR_INVERSE_DIVISOR = 6;
static const float WAVE_UTD_SLOPE_CUBIC_INDEX_DIVISOR = 480;
static const float WAVE_UTD_SLOPE_CUBIC_INVERSE_DIVISOR = 72;
static const float WAVE_UTD_SLOPE_CUBIC_CUBE_DIVISOR = 180;
/// One incident shadow-boundary term divided by sqrt(kL); epsilon is its distance from the boundary. With
/// isSlopeWanted, outSlope is its derivative with respect to epsilon (EvaluateIncidentTerm in the CPU oracle).
float2 EvaluateUtdIncidentTerm(float epsilon,
                               float wedgeIndex,
                               float distanceWavenumber,
                               bool isSlopeWanted,
                               out float2 outSlope)
{
    outSlope = float2(0);
    float halfEpsilon = epsilon * 0.5;
    float sign = epsilon < 0 ? -1.0 : 1.0;
    float factor = sqrt(2.0) * wedgeIndex * sign * cos(halfEpsilon / wedgeIndex) * EvaluateWaveSinc(halfEpsilon) /
                   EvaluateWaveSinc(halfEpsilon / wedgeIndex);
    float sine = sin(halfEpsilon);
    float2 ratio = EvaluateUtdTransitionRatio(distanceWavenumber * 2 * sine * sine);
    if (isSlopeWanted == true)
    {
        float shape = factor * sign / sqrt(2.0);
        float shapeSlope;
        if (abs(epsilon) < LUDUS_WAVE_UTD_SLOPE_SERIES_LIMIT)
        {
            float square = epsilon * epsilon;
            shapeSlope =
                epsilon * (square * (wedgeIndex / WAVE_UTD_SLOPE_CUBIC_INDEX_DIVISOR +
                                     1 / (WAVE_UTD_SLOPE_CUBIC_INVERSE_DIVISOR * wedgeIndex) -
                                     1 / (WAVE_UTD_SLOPE_CUBIC_CUBE_DIVISOR * wedgeIndex * wedgeIndex * wedgeIndex)) -
                           (wedgeIndex / WAVE_UTD_SLOPE_LINEAR_INDEX_DIVISOR +
                            1 / (WAVE_UTD_SLOPE_LINEAR_INVERSE_DIVISOR * wedgeIndex)));
        }
        else
        {
            float wedgeSine = sin(halfEpsilon / wedgeIndex);
            shapeSlope = -sine / (2 * wedgeIndex * wedgeSine * wedgeSine) +
                         cos(halfEpsilon / wedgeIndex) / wedgeSine * cos(halfEpsilon) * 0.5;
        }
        float2 bracket = ratio * (sign * distanceWavenumber * sin(epsilon)) -
                         float2(sqrt(2 * distanceWavenumber) * cos(halfEpsilon), 0);
        outSlope = (ratio * (sign * shapeSlope) + float2(-shape * bracket.y, shape * bracket.x)) * sqrt(2.0);
    }
    return ratio * factor;
}
/// One reflection shadow-boundary term of a conducting edge, tapered by 1 - exp(-X / X0) on its reflection boundary,
/// and with isSlopeWanted its derivative with respect to epsilon (EvaluateReflectionTerm in the CPU oracle).
float2 EvaluateUtdReflectionTerm(float epsilon,
                                 float wedgeIndex,
                                 float distanceWavenumber,
                                 bool isSlopeWanted,
                                 out float2 outSlope)
{
    float2 termSlope;
    float2 term = EvaluateUtdIncidentTerm(epsilon, wedgeIndex, distanceWavenumber, isSlopeWanted, termSlope);
    float sine = sin(epsilon * 0.5);
    float fade = exp(-distanceWavenumber * 2 * sine * sine / LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT);
    float weight = 1 - fade;
    outSlope = termSlope * weight +
               term * (fade * distanceWavenumber * sin(epsilon) / LUDUS_WAVE_UTD_REFLECTION_TAPER_ARGUMENT);
    return term * weight;
}
/// A straight edge segment and the unit in-face directions, perpendicular to it, of the faces meeting along it. Build
/// one from mesh triangles with TryMakeUtdEdge.
struct UtdEdge
{
    float3 BeginWorld;
    float3 EndWorld;
    float3 FaceDirectionsWorld[WAVE_UTD_MAX_EDGE_FACES];
    uint FaceCount;
};
/// One edge's diffracted field relative to the unobstructed field, and its diffraction point.
struct UtdEdgeField
{
    /// Diffracted field divided by the unobstructed free-space field of the source at the receiver: a point source's
    /// exp(-i k |R - S|) / |R - S|, or a plane wave's value at the receiver. Its phase is therefore relative to the
    /// direct path, delayed by the extra length s + s' - |R - S| of the path through PointWorld, and the direct
    /// (geometric-optics) field in the same normalization is one or zero (WaveConnectionField).
    float2 Field;
    /// A conducting edge's tapered reflection shadow-boundary terms in the same normalization: its soft (Dirichlet)
    /// field is Field - ReflectionField and its hard (Neumann) field Field + ReflectionField. Zero for an absorbing
    /// edge (UtdEdgeField::ReflectionField in the CPU oracle).
    float2 ReflectionField;
    /// Diffraction point on the edge, where the incident and diffracted rays make equal angles with it (Keller's cone).
    float3 PointWorld;
    /// The edge diffracts this pair: the point lies inside the segment, source and receiver share the exterior, and
    /// the edge is a silhouette seen from one of them. Field is zero otherwise.
    bool IsDiffracting;
};
/// The diffracted field of `edge` for an incidence whose point lies inside the edge, from its unit radial directions
/// towards the source and the receiver (ComposeUtdEdgeField in the CPU oracle). With isSlopeWanted, outAngleSlope is
/// its derivative with respect to the receiver angle minus the source angle. With isConducting, ReflectionField holds
/// the edge's tapered reflection terms and outReflectionSlope their derivative with respect to the angle sum.
UtdEdgeField ComposeUtdEdgeField(UtdEdge edge,
                                 float3 tangent,
                                 float3 sourceDirection,
                                 float3 receiverDirection,
                                 float pointAlongWorld,
                                 float distanceParameterWorld,
                                 float pathDifferenceWorld,
                                 float spreading,
                                 float wavelengthWorld,
                                 bool isSlopeWanted,
                                 bool isConducting,
                                 out float2 outAngleSlope,
                                 out float2 outReflectionSlope)
{
    UtdEdgeField result = (UtdEdgeField)0;
    outAngleSlope = float2(0);
    outReflectionSlope = float2(0);
    float3 firstFace = edge.FaceDirectionsWorld[0];
    float exteriorAngle = 2 * PI;
    if (edge.FaceCount == WAVE_UTD_MAX_EDGE_FACES)
    {
        float between = MeasureWaveAngleAbout(tangent, edge.FaceDirectionsWorld[0], edge.FaceDirectionsWorld[1]);
        float sourceFromFirst = MeasureWaveAngleAbout(tangent, edge.FaceDirectionsWorld[0], sourceDirection);
        if (sourceFromFirst < between)
        {
            exteriorAngle = between;
        }
        else
        {
            firstFace = edge.FaceDirectionsWorld[1];
            exteriorAngle = 2 * PI - between;
        }
    }
    float sourceAngle = MeasureWaveAngleAbout(tangent, firstFace, sourceDirection);
    float receiverAngle = MeasureWaveAngleAbout(tangent, firstFace, receiverDirection);
    if (sourceAngle <= 0 || sourceAngle >= exteriorAngle || receiverAngle <= 0 || receiverAngle >= exteriorAngle)
        return result;
    float wedgeIndex = exteriorAngle / PI;
    bool isSourceSilhouette = (sourceAngle < PI) != (sourceAngle > (wedgeIndex - 1) * PI);
    bool isReceiverSilhouette = (receiverAngle < PI) != (receiverAngle > (wedgeIndex - 1) * PI);
    if (isSourceSilhouette == false && isReceiverSilhouette == false)
        return result;
    float wavenumber = 2 * PI / wavelengthWorld;
    float distanceWavenumber = wavenumber * distanceParameterWorld;
    float angleDifference = receiverAngle - sourceAngle;
    float period = 2 * PI * wedgeIndex;
    float plusIndex = floor((angleDifference + PI) / period + 0.5);
    float minusIndex = floor((angleDifference - PI) / period + 0.5);
    float2 plusSlope;
    float2 minusSlope;
    float2 terms = EvaluateUtdIncidentTerm(PI + angleDifference - period * plusIndex,
                                           wedgeIndex,
                                           distanceWavenumber,
                                           isSlopeWanted,
                                           plusSlope) +
                   EvaluateUtdIncidentTerm(PI - angleDifference + period * minusIndex,
                                           wedgeIndex,
                                           distanceWavenumber,
                                           isSlopeWanted,
                                           minusSlope);
    float cycles = pathDifferenceWorld / wavelengthWorld;
    float2 delay = MakeWavePhase(-2 * PI * (cycles - floor(cycles)));
    float scale = -spreading / (2 * wedgeIndex * sqrt(2 * PI));
    float2 leading = MakeWavePhase(-WAVE_UTD_EIGHTH_TURN) * scale;
    result.Field = MultiplyWaveField(MultiplyWaveField(leading, terms), delay);
    // The plus term's epsilon grows with the angle difference and the minus term's falls.
    outAngleSlope = MultiplyWaveField(MultiplyWaveField(leading, plusSlope - minusSlope), delay);
    if (isConducting == true)
    {
        // The reflection terms take the angle sum, which both angles raise.
        float angleSum = receiverAngle + sourceAngle;
        float reflectionPlusIndex = floor((angleSum + PI) / period + 0.5);
        float reflectionMinusIndex = floor((angleSum - PI) / period + 0.5);
        float2 reflectionPlusSlope;
        float2 reflectionMinusSlope;
        float2 reflectionTerms = EvaluateUtdReflectionTerm(PI + angleSum - period * reflectionPlusIndex,
                                                           wedgeIndex,
                                                           distanceWavenumber,
                                                           isSlopeWanted,
                                                           reflectionPlusSlope) +
                                 EvaluateUtdReflectionTerm(PI - angleSum + period * reflectionMinusIndex,
                                                           wedgeIndex,
                                                           distanceWavenumber,
                                                           isSlopeWanted,
                                                           reflectionMinusSlope);
        result.ReflectionField = MultiplyWaveField(MultiplyWaveField(leading, reflectionTerms), delay);
        outReflectionSlope =
            MultiplyWaveField(MultiplyWaveField(leading, reflectionPlusSlope - reflectionMinusSlope), delay);
    }
    result.PointWorld = edge.BeginWorld + tangent * pointAlongWorld;
    result.IsDiffracting = IsFiniteBits(result.Field.x) == true && IsFiniteBits(result.Field.y) == true &&
                           IsFiniteBits(result.ReflectionField.x) == true &&
                           IsFiniteBits(result.ReflectionField.y) == true;
    if (result.IsDiffracting == false)
    {
        result.Field = float2(0);
        result.ReflectionField = float2(0);
    }
    return result;
}
/// Diffracted field of `edge` relative to the unobstructed field at receiverWorld (Kouyoumjian and Pathak's
/// coefficient; wave_edge_diffraction.cpp cites the source): for a point source at sourceWorld, or with isPlaneWave for
/// a unit plane wave along the unit propagationWorld. Matches EvaluateUtdEdgeField and EvaluateUtdPlaneWaveEdgeField in
/// the CPU oracle; the plane wave is the point source's limit as it recedes. With isConducting, ReflectionField holds
/// the conducting edge's tapered reflection terms.
UtdEdgeField EvaluateUtdIncidentEdgeBoundaryField(UtdEdge edge,
                                                  float3 sourceWorld,
                                                  float3 propagationWorld,
                                                  bool isPlaneWave,
                                                  float3 receiverWorld,
                                                  float wavelengthWorld,
                                                  bool isConducting)
{
    UtdEdgeField result = (UtdEdgeField)0;
    if (edge.FaceCount == 0 || edge.FaceCount > WAVE_UTD_MAX_EDGE_FACES || wavelengthWorld <= 0)
        return result;
    float3 edgeWorld = edge.EndWorld - edge.BeginWorld;
    float lengthWorld = length(edgeWorld);
    if (lengthWorld <= 0 || IsFiniteBits(lengthWorld) == false)
        return result;
    float3 tangent = edgeWorld / lengthWorld;
    float3 receiverOffsetWorld = receiverWorld - edge.BeginWorld;
    float receiverAlongWorld = dot(receiverOffsetWorld, tangent);
    float3 receiverRadialWorld = receiverOffsetWorld - tangent * receiverAlongWorld;
    float receiverRadiusWorld = length(receiverRadialWorld);
    if (receiverRadiusWorld <= 0)
        return result;
    float pointAlongWorld;
    float3 sourceDirection;
    float distanceParameterWorld;
    // The path difference is pathScale * |u + u'|^2, and spreading is |R - S| / (s + s').
    float pathScaleWorld;
    float spreading;
    if (isPlaneWave == true)
    {
        // Keller's cone: the diffracted ray leaves at the plane wave's angle beta0 to the edge, cos(beta0) = d . t.
        float propagationAlong = dot(propagationWorld, tangent);
        float3 propagationRadial = propagationWorld - tangent * propagationAlong;
        float sineIncidence = length(propagationRadial);
        if (sineIncidence <= 0 || IsFiniteBits(sineIncidence) == false)
            return result;
        pointAlongWorld = receiverAlongWorld - receiverRadiusWorld * propagationAlong / sineIncidence;
        sourceDirection = -propagationRadial / sineIncidence;
        distanceParameterWorld = receiverRadiusWorld * sineIncidence;
        pathScaleWorld = distanceParameterWorld * 0.5;
        spreading = 1;
    }
    else
    {
        float3 sourceOffsetWorld = sourceWorld - edge.BeginWorld;
        float sourceAlongWorld = dot(sourceOffsetWorld, tangent);
        float3 sourceRadialWorld = sourceOffsetWorld - tangent * sourceAlongWorld;
        float sourceRadiusWorld = length(sourceRadialWorld);
        if (sourceRadiusWorld <= 0)
            return result;
        pointAlongWorld = sourceAlongWorld + (receiverAlongWorld - sourceAlongWorld) * sourceRadiusWorld /
                                                 (sourceRadiusWorld + receiverRadiusWorld);
        sourceDirection = sourceRadialWorld / sourceRadiusWorld;
        float incidentAlongWorld = pointAlongWorld - sourceAlongWorld;
        float diffractedAlongWorld = receiverAlongWorld - pointAlongWorld;
        float incidentWorld = sqrt(sourceRadiusWorld * sourceRadiusWorld + incidentAlongWorld * incidentAlongWorld);
        float diffractedWorld =
            sqrt(receiverRadiusWorld * receiverRadiusWorld + diffractedAlongWorld * diffractedAlongWorld);
        float pathWorld = incidentWorld + diffractedWorld;
        float directDistanceWorld = length(receiverWorld - sourceWorld);
        float sineIncidence = sourceRadiusWorld / incidentWorld;
        distanceParameterWorld = diffractedWorld * incidentWorld * sineIncidence * sineIncidence / pathWorld;
        pathScaleWorld = sourceRadiusWorld * receiverRadiusWorld / (pathWorld + directDistanceWorld);
        spreading = directDistanceWorld / pathWorld;
    }
    if (pointAlongWorld <= 0 || pointAlongWorld >= lengthWorld || IsFiniteBits(pointAlongWorld) == false)
        return result;
    float3 receiverDirection = receiverRadialWorld / receiverRadiusWorld;
    float3 directionSum = sourceDirection + receiverDirection;
    float2 unusedSlope;
    float2 unusedReflectionSlope;
    return ComposeUtdEdgeField(edge,
                               tangent,
                               sourceDirection,
                               receiverDirection,
                               pointAlongWorld,
                               distanceParameterWorld,
                               pathScaleWorld * dot(directionSum, directionSum),
                               spreading,
                               wavelengthWorld,
                               false,
                               isConducting,
                               unusedSlope,
                               unusedReflectionSlope);
}
/// The absorbing edge's EvaluateUtdIncidentEdgeBoundaryField.
UtdEdgeField EvaluateUtdIncidentEdgeField(UtdEdge edge,
                                          float3 sourceWorld,
                                          float3 propagationWorld,
                                          bool isPlaneWave,
                                          float3 receiverWorld,
                                          float wavelengthWorld)
{
    return EvaluateUtdIncidentEdgeBoundaryField(edge,
                                                sourceWorld,
                                                propagationWorld,
                                                isPlaneWave,
                                                receiverWorld,
                                                wavelengthWorld,
                                                false);
}
/// Diffracted field of `edge` for a point source and receiver, in metres and at wavelengthWorld metres; matches
/// EvaluateUtdEdgeField in the CPU oracle. The field keeps the incident shadow-boundary terms of Kouyoumjian and
/// Pathak's wedge coefficient (an absorbing edge; wave_edge_diffraction.cpp cites the sources and declares the
/// departures). Sum it with the direct field through WaveConnectionField.
UtdEdgeField EvaluateUtdEdgeField(UtdEdge edge, float3 sourceWorld, float3 receiverWorld, float wavelengthWorld)
{
    return EvaluateUtdIncidentEdgeField(edge, sourceWorld, float3(0), false, receiverWorld, wavelengthWorld);
}
/// The edge from beginWorld to endWorld of a triangle mesh, with one face per triangle that has the edge (CPU twin
/// TryMakeUtdEdge in wave_edge_diffraction.h). Each opposite corner is that triangle's third corner, the one not on the
/// edge; its offset from the edge line becomes the face's unit in-face direction. Pass faceCount 1 for a boundary edge
/// (a thin half-plane; secondOppositeWorld is ignored) or 2 for an edge two triangles share (a wedge). The faces need
/// no winding or outward normal: EvaluateUtdEdgeField takes the exterior to be the angular sector between them that
/// holds the source. A flat edge, whose faces are coplanar, never diffracts. Returns false, with outEdge zeroed, for
/// another face count, a zero-length edge or a triangle whose third corner lies on the edge line.
bool TryMakeUtdEdge(float3 beginWorld,
                    float3 endWorld,
                    float3 firstOppositeWorld,
                    float3 secondOppositeWorld,
                    uint faceCount,
                    out UtdEdge outEdge)
{
    outEdge = (UtdEdge)0;
    if (faceCount == 0 || faceCount > WAVE_UTD_MAX_EDGE_FACES)
        return false;
    float3 edgeWorld = endWorld - beginWorld;
    float lengthWorld = length(edgeWorld);
    if (lengthWorld <= 0 || IsFiniteBits(lengthWorld) == false)
        return false;
    float3 tangent = edgeWorld / lengthWorld;
    UtdEdge edge = (UtdEdge)0;
    edge.BeginWorld = beginWorld;
    edge.EndWorld = endWorld;
    edge.FaceCount = faceCount;
    for (uint face = 0; face < faceCount; ++face)
    {
        float3 offsetWorld = (face == 0 ? firstOppositeWorld : secondOppositeWorld) - beginWorld;
        float3 inFaceWorld = offsetWorld - tangent * dot(offsetWorld, tangent);
        float inFaceLength = length(inFaceWorld);
        if (inFaceLength <= 0 || IsFiniteBits(inFaceLength) == false)
            return false;
        edge.FaceDirectionsWorld[face] = inFaceWorld / inFaceLength;
    }
    outEdge = edge;
    return true;
}
/// One light-to-receiver connection's coherent field at a single wavelength (CPU twin WaveConnectionField in
/// wave_edge_diffraction.h). Field is relative to the unobstructed free-space field of the source at ReceiverWorld,
/// the normalization of UtdEdgeField.Field: the geometric-optics (direct) term is (1, 0) when the straight connection
/// is visible and zero when it is blocked, and each diffracting edge adds its diffracted field. The direct and
/// diffracted fields therefore interfere, and the shadow boundary is counted once: the edge field supplies the
/// light that the binary direct term loses across it. GetWaveConnectionPower is the factor that multiplies the
/// connection's unobstructed (unshadowed) contribution, such as a light sample's radiance times the BSDF and cosine.
/// Each sample of an area light is its own point source; add the powers of different samples, never their fields.
struct WaveConnectionField
{
    /// Sum of the direct and diffracted fields, relative to the unobstructed field at ReceiverWorld.
    float2 Field;
    /// Point source, unused for a plane wave.
    float3 SourceWorld;
    /// Unit propagation direction of a plane wave (a distant source), from the source towards the receiver.
    float3 PropagationWorld;
    float3 ReceiverWorld;
    float WavelengthWorld;
    bool IsPlaneWave;
    /// Edges whose fields were added because they diffract this connection.
    uint DiffractingEdgeCount;
};
/// A point source's connection holding only its geometric-optics field: (1, 0) when isVisible, otherwise zero. Use the
/// light sample's position as the source, the shading point as the receiver and the wavelength in world units.
WaveConnectionField
BeginWaveConnectionField(float3 sourceWorld, float3 receiverWorld, float wavelengthWorld, bool isVisible)
{
    WaveConnectionField connection = (WaveConnectionField)0;
    connection.Field = float2(isVisible == true ? 1 : 0, 0);
    connection.SourceWorld = sourceWorld;
    connection.ReceiverWorld = receiverWorld;
    connection.WavelengthWorld = wavelengthWorld;
    return connection;
}
/// A distant (directional) source's connection: a unit plane wave travelling along the unit propagationWorld, relative
/// to that plane wave at the receiver.
WaveConnectionField
BeginDistantWaveConnectionField(float3 propagationWorld, float3 receiverWorld, float wavelengthWorld, bool isVisible)
{
    WaveConnectionField connection = BeginWaveConnectionField(float3(0), receiverWorld, wavelengthWorld, isVisible);
    connection.PropagationWorld = propagationWorld;
    connection.IsPlaneWave = true;
    return connection;
}
/// Add `edge`'s diffracted field to the connection (EvaluateUtdEdgeField, or its plane-wave limit). Returns whether the
/// edge diffracts this connection; a non-diffracting edge, including one whose diffraction point is off the segment,
/// leaves the connection unchanged. The field is that of an unoccluded edge: test the visibility of the diffracted path
/// (source to PointWorld to receiver) yourself when other geometry may block it.
bool AddUtdEdgeToWaveConnectionField(inout WaveConnectionField inoutConnection, UtdEdge edge)
{
    UtdEdgeField diffracted = EvaluateUtdIncidentEdgeField(edge,
                                                           inoutConnection.SourceWorld,
                                                           inoutConnection.PropagationWorld,
                                                           inoutConnection.IsPlaneWave,
                                                           inoutConnection.ReceiverWorld,
                                                           inoutConnection.WavelengthWorld);
    if (diffracted.IsDiffracting == false)
        return false;
    inoutConnection.Field += diffracted.Field;
    ++inoutConnection.DiffractingEdgeCount;
    return true;
}
/// |Field|^2: the connection's power relative to its unobstructed power.
float GetWaveConnectionPower(WaveConnectionField connection)
{
    return dot(connection.Field, connection.Field);
}
/// Unobstructed free-space field at receiverWorld of a unit point source at sourceWorld: exp(-i k r) / r, with r the
/// distance in metres and k = 2 pi / wavelengthWorld (CPU twin EvaluateWaveFreeSpaceField in wave_edge_diffraction.h).
/// It is the reference that BeginWaveConnectionField, EvaluateUtdEdgeField and WaveConnectionField.Field are relative
/// to: multiply a relative field by it for the absolute field, for example to add the fields of several mutually
/// coherent source points (with their own source phases). Its power is 1 / r^2. Zero for a zero distance or a
/// nonpositive wavelength. The phase is reduced to whole wavelengths before the cosine, so binary32 keeps it while r /
/// wavelengthWorld stays far below 2^24.
float2 EvaluateWaveFreeSpaceField(float3 sourceWorld, float3 receiverWorld, float wavelengthWorld)
{
    float distanceWorld = length(receiverWorld - sourceWorld);
    if (distanceWorld <= 0 || wavelengthWorld <= 0 || IsFiniteBits(distanceWorld) == false)
        return float2(0);
    float cycles = distanceWorld / wavelengthWorld;
    return MakeWavePhase(-2 * PI * (cycles - floor(cycles))) / distanceWorld;
}
/// Double-float counterpart of EvaluateWaveFreeSpaceField: exp(-i k r) / r for a unit point source at sourceWorld
/// and receiver at receiverWorld, both stored as float32. Computes the distance and fractional cycles of r / wavelength
/// in DoubleFloat (~48 significant bits), keeping propagation phase accurate over many thousands of wavelengths on
/// Metal and WebGPU without float64. Use in compute or ray passes (safe math); Metal raster stages reject DoubleFloat.
float2 EvaluateWaveFreeSpaceFieldDoubleFloat(float3 sourceWorld, float3 receiverWorld, float wavelengthWorld)
{
    if (wavelengthWorld <= 0 || IsFiniteBits(wavelengthWorld) == false)
        return float2(0);
    DoubleFloat distanceWorld = ComputeDoubleFloatDistance(sourceWorld, receiverWorld);
    float distanceF32 = RoundDoubleFloatToFloat32(distanceWorld);
    if (distanceF32 <= 0 || IsFiniteBits(distanceF32) == false)
        return float2(0);
    DoubleFloat cycles = ComputeDoubleFloatFractionalCycles(distanceWorld, MakeDoubleFloat(wavelengthWorld));
    Complex32 phasor = EvaluateDoubleFloatPhase(NegateDoubleFloat(cycles));
    return float2(phasor.Real, phasor.Imaginary) / distanceF32;
}
