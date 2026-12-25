// Generated from wave_utd_edge.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// One edge's UTD field and the coherent light connection that adds it to the direct field, without scene queries; the
// scene UTD operator in wave_edge_diffraction.slang builds on them. See wave_edge_diffraction.cpp for the declared
// field, attribution (Steinberg and Pharr 2026, Section 5.2.2; Kouyoumjian and Pathak 1974; Keller 1962) and limits.
// The includer provides PI and IsFiniteBits, as scene_shader.slang does.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_field.slang"
typealias LudusWaveUtdEdgeArray139 = float3[2];
UtdEdgeField LudusWaveUtdEdgeZero0()
{
    UtdEdgeField value;
    value.Field = float2(0.0f);
    value.ReflectionField = float2(0.0f);
    value.PointWorld = float3(0.0f);
    value.IsDiffracting = false;
    return value;
}
UtdUnboundedEdgeField LudusWaveUtdEdgeZero1()
{
    UtdUnboundedEdgeField value;
    value.Field = float2(0.0f);
    value.PointWorld = float3(0.0f);
    value.DistanceWavenumber = 0.0f;
    value.PathPhase = 0.0f;
    value.IsDirectVisible = false;
    value.IsValid = false;
    return value;
}
LudusWaveUtdEdgeArray139 LudusWaveUtdEdgeZero2()
{
    LudusWaveUtdEdgeArray139 value;
    for (uint i = 0u; i < 2u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
UtdEdge LudusWaveUtdEdgeZero3()
{
    UtdEdge value;
    value.BeginWorld = float3(0.0f);
    value.EndWorld = float3(0.0f);
    value.FaceDirectionsWorld = LudusWaveUtdEdgeZero2();
    value.FaceCount = 0u;
    return value;
}
WaveConnectionField LudusWaveUtdEdgeZero4()
{
    WaveConnectionField value;
    value.Field = float2(0.0f);
    value.SourceWorld = float3(0.0f);
    value.PropagationWorld = float3(0.0f);
    value.ReceiverWorld = float3(0.0f);
    value.WavelengthWorld = 0.0f;
    value.IsPlaneWave = false;
    value.DiffractingEdgeCount = 0u;
    return value;
}
#line 18 "wave_utd_edge.lusl"
static const float WAVE_UTD_EIGHTH_TURN = 0.25f * PI;
static const float WAVE_UTD_SINC_SECOND_TERM = 1.0f / 6.0f;
static const uint WAVE_UTD_TRIANGLE_CORNERS = 3u;
static const uint WAVE_UTD_NO_CORNER = WAVE_UTD_TRIANGLE_CORNERS;
#line 23 "wave_utd_edge.lusl"
static const uint WAVE_UTD_CORNER_INDEX_SUM = 3u;
#line 25 "wave_utd_edge.lusl"
static const uint WAVE_UTD_MAX_EDGE_FACES = 2u;
static const uint WAVE_UTD_NO_TRIANGLE = 4294967295u;
#line 28 "wave_utd_edge.lusl"
float EvaluateWaveSinc(float value)
{
    return (abs(value) < 0.0001f) ? (1.0f - ((value * value) * WAVE_UTD_SINC_SECOND_TERM)) : (sin(value) / value);
}
#line 35 "wave_utd_edge.lusl"
float MeasureWaveAngleAbout(float3 axis, float3 reference, float3 direction)
{
    float sine = dot(cross(reference, direction), axis);
    float cosine = dot(reference, direction);
    float angle = (cosine == 0.0f) ? ((sine < 0.0f) ? ((-0.5f) * PI) : ((sine > 0.0f) ? (0.5f * PI) : 0.0f)) : atan2(sine, cosine);
    return (angle < 0.0f) ? (angle + (2.0f * PI)) : angle;
}
#line 43 "wave_utd_edge.lusl"
float2 EvaluateUtdTransitionRatio(float argument)
{
    float root = sqrt(argument);
    if (argument < 2.25f)
    {
        float2 sum = float2(0.0f);
        float2 rotation = float2(1.0f, 0.0f);
        float magnitude = root;
        for (uint term = 0u; term < 32u; term++)
        {
            sum += rotation * (magnitude / float((2u * term) + 1u));
            rotation = float2(rotation.y, -rotation.x);
            magnitude *= argument / float(term + 1u);
        }
        float halfRootPi = sqrt(PI) * 0.5f;
        float2 tail = float2(halfRootPi * cos(WAVE_UTD_EIGHTH_TURN), (-halfRootPi) * sin(WAVE_UTD_EIGHTH_TURN)) - sum;
        float2 rotated = MultiplyWaveField(MakeWavePhase(argument), tail);
        return float2((-2.0f) * rotated.y, 2.0f * rotated.x);
    }
    float2 rotation = MakeWavePhase(WAVE_UTD_EIGHTH_TURN);
    float2 z = rotation * root;
    float2 denominator = z;
    for (uint level = 48u; level > 0u; level--)
    {
#line 66 "wave_utd_edge.lusl"
        denominator = z + DivideWaveField(float2(float(level) * 0.5f, 0.0f), denominator);
    }
#line 67 "wave_utd_edge.lusl"
    return DivideWaveField(rotation, denominator);
}
#line 70 "wave_utd_edge.lusl"
static const float WAVE_UTD_SLOPE_LINEAR_INDEX_DIVISOR = 12.0f;
static const float WAVE_UTD_SLOPE_LINEAR_INVERSE_DIVISOR = 6.0f;
static const float WAVE_UTD_SLOPE_CUBIC_INDEX_DIVISOR = 480.0f;
static const float WAVE_UTD_SLOPE_CUBIC_INVERSE_DIVISOR = 72.0f;
static const float WAVE_UTD_SLOPE_CUBIC_CUBE_DIVISOR = 180.0f;
#line 77 "wave_utd_edge.lusl"
float2 EvaluateUtdIncidentTerm(float epsilon, float wedgeIndex, float distanceWavenumber, bool isSlopeWanted, out float2 outSlope)
{
#line 83 "wave_utd_edge.lusl"
    outSlope = float2(0.0f);
    float halfEpsilon = epsilon * 0.5f;
    float sign = (epsilon < 0.0f) ? (-1.0f) : 1.0f;
    float factor = ((((sqrt(2.0f) * wedgeIndex) * sign) * cos(halfEpsilon / wedgeIndex)) * EvaluateWaveSinc(halfEpsilon)) / EvaluateWaveSinc(halfEpsilon / wedgeIndex);
#line 88 "wave_utd_edge.lusl"
    float sine = sin(halfEpsilon);
    float2 ratio = EvaluateUtdTransitionRatio(((distanceWavenumber * 2.0f) * sine) * sine);
    if (isSlopeWanted == true)
    {
        float shape = (factor * sign) / sqrt(2.0f);
        float shapeSlope;
        if (abs(epsilon) < 0.125f)
        {
            float square = epsilon * epsilon;
            shapeSlope = epsilon * ((square * (((wedgeIndex / WAVE_UTD_SLOPE_CUBIC_INDEX_DIVISOR) + (1.0f / (WAVE_UTD_SLOPE_CUBIC_INVERSE_DIVISOR * wedgeIndex))) - (1.0f / (((WAVE_UTD_SLOPE_CUBIC_CUBE_DIVISOR * wedgeIndex) * wedgeIndex) * wedgeIndex)))) - ((wedgeIndex / WAVE_UTD_SLOPE_LINEAR_INDEX_DIVISOR) + (1.0f / (WAVE_UTD_SLOPE_LINEAR_INVERSE_DIVISOR * wedgeIndex))));
        }
        else
        {
#line 106 "wave_utd_edge.lusl"
            float wedgeSine = sin(halfEpsilon / wedgeIndex);
            shapeSlope = ((-sine) / (((2.0f * wedgeIndex) * wedgeSine) * wedgeSine)) + (((cos(halfEpsilon / wedgeIndex) / wedgeSine) * cos(halfEpsilon)) * 0.5f);
        }
#line 110 "wave_utd_edge.lusl"
        float2 bracket = (ratio * ((sign * distanceWavenumber) * sin(epsilon))) - float2(sqrt(2.0f * distanceWavenumber) * cos(halfEpsilon), 0.0f);
#line 112 "wave_utd_edge.lusl"
        outSlope = ((ratio * (sign * shapeSlope)) + float2((-shape) * bracket.y, shape * bracket.x)) * sqrt(2.0f);
    }
    return ratio * factor;
}
#line 118 "wave_utd_edge.lusl"
float2 EvaluateUtdReflectionTerm(float epsilon, float wedgeIndex, float distanceWavenumber, bool isSlopeWanted, out float2 outSlope)
{
#line 124 "wave_utd_edge.lusl"
    float2 termSlope;
    float2 term = EvaluateUtdIncidentTerm(epsilon, wedgeIndex, distanceWavenumber, isSlopeWanted, termSlope);
    float sine = sin(epsilon * 0.5f);
    float fade = exp(((((-distanceWavenumber) * 2.0f) * sine) * sine) / 1.0f);
    float weight = 1.0f - fade;
    outSlope = (termSlope * weight) + (term * (((fade * distanceWavenumber) * sin(epsilon)) / 1.0f));
#line 131 "wave_utd_edge.lusl"
    return term * weight;
}
#line 135 "wave_utd_edge.lusl"
struct UtdEdge
{
    float3 BeginWorld;
    float3 EndWorld;
    float3 FaceDirectionsWorld[2];
    uint FaceCount;
};
#line 143 "wave_utd_edge.lusl"
struct UtdEdgeField
{
#line 149 "wave_utd_edge.lusl"
    float2 Field;
#line 153 "wave_utd_edge.lusl"
    float2 ReflectionField;
#line 155 "wave_utd_edge.lusl"
    float3 PointWorld;
#line 158 "wave_utd_edge.lusl"
    bool IsDiffracting;
};
#line 164 "wave_utd_edge.lusl"
UtdEdgeField ComposeUtdEdgeField(UtdEdge edge, float3 tangent, float3 sourceDirection, float3 receiverDirection, float pointAlongWorld, float distanceParameterWorld, float pathDifferenceWorld, float spreading, float wavelengthWorld, bool isSlopeWanted, bool isConducting, out float2 outAngleSlope, out float2 outReflectionSlope)
{
#line 178 "wave_utd_edge.lusl"
    UtdEdgeField result = LudusWaveUtdEdgeZero0();
    outAngleSlope = float2(0.0f);
    outReflectionSlope = float2(0.0f);
    float3 firstFace = edge.FaceDirectionsWorld[0u];
    float exteriorAngle = 2.0f * PI;
    if (edge.FaceCount == WAVE_UTD_MAX_EDGE_FACES)
    {
        float between = MeasureWaveAngleAbout(tangent, edge.FaceDirectionsWorld[0u], edge.FaceDirectionsWorld[1u]);
        float sourceFromFirst = MeasureWaveAngleAbout(tangent, edge.FaceDirectionsWorld[0u], sourceDirection);
        if (sourceFromFirst < between)
        {
            exteriorAngle = between;
        }
        else
        {
            firstFace = edge.FaceDirectionsWorld[1u];
            exteriorAngle = (2.0f * PI) - between;
        }
    }
    float sourceAngle = MeasureWaveAngleAbout(tangent, firstFace, sourceDirection);
    float receiverAngle = MeasureWaveAngleAbout(tangent, firstFace, receiverDirection);
    if ((((sourceAngle <= 0.0f) || (sourceAngle >= exteriorAngle)) || (receiverAngle <= 0.0f)) || (receiverAngle >= exteriorAngle))
    {
#line 200 "wave_utd_edge.lusl"
        return result;
    }
#line 201 "wave_utd_edge.lusl"
    float wedgeIndex = exteriorAngle / PI;
    bool isSourceSilhouette = (sourceAngle < PI) != (sourceAngle > ((wedgeIndex - 1.0f) * PI));
    bool isReceiverSilhouette = (receiverAngle < PI) != (receiverAngle > ((wedgeIndex - 1.0f) * PI));
    if ((isSourceSilhouette == false) && (isReceiverSilhouette == false))
    {
#line 205 "wave_utd_edge.lusl"
        return result;
    }
#line 206 "wave_utd_edge.lusl"
    float wavenumber = (2.0f * PI) / wavelengthWorld;
    float distanceWavenumber = wavenumber * distanceParameterWorld;
    float angleDifference = receiverAngle - sourceAngle;
    float period = (2.0f * PI) * wedgeIndex;
    float plusIndex = floor(((angleDifference + PI) / period) + 0.5f);
    float minusIndex = floor(((angleDifference - PI) / period) + 0.5f);
    float2 plusSlope;
    float2 minusSlope;
    float2 terms = EvaluateUtdIncidentTerm((PI + angleDifference) - (period * plusIndex), wedgeIndex, distanceWavenumber, isSlopeWanted, plusSlope) + EvaluateUtdIncidentTerm((PI - angleDifference) + (period * minusIndex), wedgeIndex, distanceWavenumber, isSlopeWanted, minusSlope);
#line 224 "wave_utd_edge.lusl"
    float cycles = pathDifferenceWorld / wavelengthWorld;
    float2 delay = MakeWavePhase(((-2.0f) * PI) * (cycles - floor(cycles)));
    float scale = (-spreading) / ((2.0f * wedgeIndex) * sqrt(2.0f * PI));
    float2 leading = MakeWavePhase(-WAVE_UTD_EIGHTH_TURN) * scale;
    result.Field = MultiplyWaveField(MultiplyWaveField(leading, terms), delay);
#line 230 "wave_utd_edge.lusl"
    outAngleSlope = MultiplyWaveField(MultiplyWaveField(leading, plusSlope - minusSlope), delay);
    if (isConducting == true)
    {
#line 234 "wave_utd_edge.lusl"
        float angleSum = receiverAngle + sourceAngle;
        float reflectionPlusIndex = floor(((angleSum + PI) / period) + 0.5f);
        float reflectionMinusIndex = floor(((angleSum - PI) / period) + 0.5f);
        float2 reflectionPlusSlope;
        float2 reflectionMinusSlope;
        float2 reflectionTerms = EvaluateUtdReflectionTerm((PI + angleSum) - (period * reflectionPlusIndex), wedgeIndex, distanceWavenumber, isSlopeWanted, reflectionPlusSlope) + EvaluateUtdReflectionTerm((PI - angleSum) + (period * reflectionMinusIndex), wedgeIndex, distanceWavenumber, isSlopeWanted, reflectionMinusSlope);
#line 249 "wave_utd_edge.lusl"
        result.ReflectionField = MultiplyWaveField(MultiplyWaveField(leading, reflectionTerms), delay);
        outReflectionSlope = MultiplyWaveField(MultiplyWaveField(leading, reflectionPlusSlope - reflectionMinusSlope), delay);
    }
#line 253 "wave_utd_edge.lusl"
    result.PointWorld = edge.BeginWorld + (tangent * pointAlongWorld);
    result.IsDiffracting = (((IsFiniteBits(result.Field.x) == true) && (IsFiniteBits(result.Field.y) == true)) && (IsFiniteBits(result.ReflectionField.x) == true)) && (IsFiniteBits(result.ReflectionField.y) == true);
#line 257 "wave_utd_edge.lusl"
    if (result.IsDiffracting == false)
    {
        result.Field = float2(0.0f);
        result.ReflectionField = float2(0.0f);
    }
    return result;
}
#line 269 "wave_utd_edge.lusl"
UtdEdgeField EvaluateUtdIncidentEdgeBoundaryField(UtdEdge edge, float3 sourceWorld, float3 propagationWorld, bool isPlaneWave, float3 receiverWorld, float wavelengthWorld, bool isConducting)
{
#line 277 "wave_utd_edge.lusl"
    UtdEdgeField result = LudusWaveUtdEdgeZero0();
    if (((edge.FaceCount == 0u) || (edge.FaceCount > WAVE_UTD_MAX_EDGE_FACES)) || (wavelengthWorld <= 0.0f))
    {
#line 279 "wave_utd_edge.lusl"
        return result;
    }
#line 280 "wave_utd_edge.lusl"
    float3 edgeWorld = edge.EndWorld - edge.BeginWorld;
    float lengthWorld = length(edgeWorld);
    if ((lengthWorld <= 0.0f) || (IsFiniteBits(lengthWorld) == false))
    {
#line 283 "wave_utd_edge.lusl"
        return result;
    }
#line 284 "wave_utd_edge.lusl"
    float3 tangent = edgeWorld / lengthWorld;
    float3 receiverOffsetWorld = receiverWorld - edge.BeginWorld;
    float receiverAlongWorld = dot(receiverOffsetWorld, tangent);
    float3 receiverRadialWorld = receiverOffsetWorld - (tangent * receiverAlongWorld);
    float receiverRadiusWorld = length(receiverRadialWorld);
    if (receiverRadiusWorld <= 0.0f)
    {
#line 290 "wave_utd_edge.lusl"
        return result;
    }
#line 291 "wave_utd_edge.lusl"
    float pointAlongWorld;
    float3 sourceDirection;
    float distanceParameterWorld;
#line 295 "wave_utd_edge.lusl"
    float pathScaleWorld;
    float spreading;
    if (isPlaneWave == true)
    {
#line 300 "wave_utd_edge.lusl"
        float propagationAlong = dot(propagationWorld, tangent);
        float3 propagationRadial = propagationWorld - (tangent * propagationAlong);
        float sineIncidence = length(propagationRadial);
        if ((sineIncidence <= 0.0f) || (IsFiniteBits(sineIncidence) == false))
        {
#line 304 "wave_utd_edge.lusl"
            return result;
        }
#line 305 "wave_utd_edge.lusl"
        pointAlongWorld = receiverAlongWorld - ((receiverRadiusWorld * propagationAlong) / sineIncidence);
        sourceDirection = (-propagationRadial) / sineIncidence;
        distanceParameterWorld = receiverRadiusWorld * sineIncidence;
        pathScaleWorld = distanceParameterWorld * 0.5f;
        spreading = 1.0f;
    }
    else
    {
        float3 sourceOffsetWorld = sourceWorld - edge.BeginWorld;
        float sourceAlongWorld = dot(sourceOffsetWorld, tangent);
        float3 sourceRadialWorld = sourceOffsetWorld - (tangent * sourceAlongWorld);
        float sourceRadiusWorld = length(sourceRadialWorld);
        if (sourceRadiusWorld <= 0.0f)
        {
#line 318 "wave_utd_edge.lusl"
            return result;
        }
#line 319 "wave_utd_edge.lusl"
        pointAlongWorld = sourceAlongWorld + (((receiverAlongWorld - sourceAlongWorld) * sourceRadiusWorld) / (sourceRadiusWorld + receiverRadiusWorld));
#line 321 "wave_utd_edge.lusl"
        sourceDirection = sourceRadialWorld / sourceRadiusWorld;
        float incidentAlongWorld = pointAlongWorld - sourceAlongWorld;
        float diffractedAlongWorld = receiverAlongWorld - pointAlongWorld;
        float incidentWorld = sqrt((sourceRadiusWorld * sourceRadiusWorld) + (incidentAlongWorld * incidentAlongWorld));
        float diffractedWorld = sqrt((receiverRadiusWorld * receiverRadiusWorld) + (diffractedAlongWorld * diffractedAlongWorld));
#line 327 "wave_utd_edge.lusl"
        float pathWorld = incidentWorld + diffractedWorld;
        float directDistanceWorld = length(receiverWorld - sourceWorld);
        float sineIncidence = sourceRadiusWorld / incidentWorld;
        distanceParameterWorld = (((diffractedWorld * incidentWorld) * sineIncidence) * sineIncidence) / pathWorld;
        pathScaleWorld = (sourceRadiusWorld * receiverRadiusWorld) / (pathWorld + directDistanceWorld);
        spreading = directDistanceWorld / pathWorld;
    }
    if (((pointAlongWorld <= 0.0f) || (pointAlongWorld >= lengthWorld)) || (IsFiniteBits(pointAlongWorld) == false))
    {
#line 335 "wave_utd_edge.lusl"
        return result;
    }
#line 336 "wave_utd_edge.lusl"
    float3 receiverDirection = receiverRadialWorld / receiverRadiusWorld;
    float3 directionSum = sourceDirection + receiverDirection;
    float2 unusedSlope;
    float2 unusedReflectionSlope;
    return ComposeUtdEdgeField(edge, tangent, sourceDirection, receiverDirection, pointAlongWorld, distanceParameterWorld, pathScaleWorld * dot(directionSum, directionSum), spreading, wavelengthWorld, false, isConducting, unusedSlope, unusedReflectionSlope);
}
#line 355 "wave_utd_edge.lusl"
UtdEdgeField EvaluateUtdIncidentEdgeField(UtdEdge edge, float3 sourceWorld, float3 propagationWorld, bool isPlaneWave, float3 receiverWorld, float wavelengthWorld)
{
#line 362 "wave_utd_edge.lusl"
    return EvaluateUtdIncidentEdgeBoundaryField(edge, sourceWorld, propagationWorld, isPlaneWave, receiverWorld, wavelengthWorld, false);
}
#line 374 "wave_utd_edge.lusl"
UtdEdgeField EvaluateUtdEdgeField(UtdEdge edge, float3 sourceWorld, float3 receiverWorld, float wavelengthWorld)
{
    return EvaluateUtdIncidentEdgeField(edge, sourceWorld, float3(0.0f), false, receiverWorld, wavelengthWorld);
}
#line 380 "wave_utd_edge.lusl"
struct UtdUnboundedEdge
{
    float3 PointWorld;
    float3 TangentWorld;
    float3 FaceDirectionWorld;
};
#line 387 "wave_utd_edge.lusl"
struct UtdUnboundedEdgeField
{
#line 390 "wave_utd_edge.lusl"
    float2 Field;
#line 392 "wave_utd_edge.lusl"
    float3 PointWorld;
#line 394 "wave_utd_edge.lusl"
    float DistanceWavenumber;
#line 396 "wave_utd_edge.lusl"
    float PathPhase;
#line 399 "wave_utd_edge.lusl"
    bool IsDirectVisible;
#line 401 "wave_utd_edge.lusl"
    bool IsValid;
};
#line 406 "wave_utd_edge.lusl"
UtdUnboundedEdgeField EvaluateUtdUnboundedEdgeField(UtdUnboundedEdge edge, float3 sourceWorld, float3 propagationWorld, bool isPlaneWave, float3 receiverWorld, float wavelengthWorld)
{
#line 413 "wave_utd_edge.lusl"
    UtdUnboundedEdgeField result = LudusWaveUtdEdgeZero1();
    float3 tangent = edge.TangentWorld;
    float3 receiverOffsetWorld = receiverWorld - edge.PointWorld;
    float receiverAlongWorld = dot(receiverOffsetWorld, tangent);
    float3 receiverRadialWorld = receiverOffsetWorld - (tangent * receiverAlongWorld);
    float receiverRadiusWorld = length(receiverRadialWorld);
    float3 sourceOffsetWorld = sourceWorld - edge.PointWorld;
    float sourceAlongWorld = dot(sourceOffsetWorld, tangent);
    float propagationAlong = dot(propagationWorld, tangent);
#line 423 "wave_utd_edge.lusl"
    float3 sourceRadial = (isPlaneWave == true) ? ((tangent * propagationAlong) - propagationWorld) : (sourceOffsetWorld - (tangent * sourceAlongWorld));
#line 425 "wave_utd_edge.lusl"
    float sourceRadius = length(sourceRadial);
    if ((((sourceRadius > 0.0f) == false) || ((receiverRadiusWorld > 0.0f) == false)) || ((wavelengthWorld > 0.0f) == false))
    {
#line 427 "wave_utd_edge.lusl"
        return result;
    }
#line 428 "wave_utd_edge.lusl"
    float3 sourceDirection = sourceRadial / sourceRadius;
    float3 receiverDirection = receiverRadialWorld / receiverRadiusWorld;
    float pointAlongWorld;
    float distanceParameterWorld;
    float pathScaleWorld;
    float spreading;
    if (isPlaneWave == true)
    {
        pointAlongWorld = receiverAlongWorld - ((receiverRadiusWorld * propagationAlong) / sourceRadius);
        distanceParameterWorld = receiverRadiusWorld * sourceRadius;
        pathScaleWorld = distanceParameterWorld * 0.5f;
        spreading = 1.0f;
    }
    else
    {
        float radiusSumWorld = sourceRadius + receiverRadiusWorld;
        float alongWorld = receiverAlongWorld - sourceAlongWorld;
        pointAlongWorld = sourceAlongWorld + ((alongWorld * sourceRadius) / radiusSumWorld);
#line 447 "wave_utd_edge.lusl"
        float pathWorld = sqrt((radiusSumWorld * radiusSumWorld) + (alongWorld * alongWorld));
        float directWorld = length(receiverWorld - sourceWorld);
        distanceParameterWorld = (sourceRadius * receiverRadiusWorld) / pathWorld;
        pathScaleWorld = (sourceRadius * receiverRadiusWorld) / (pathWorld + directWorld);
        spreading = directWorld / pathWorld;
    }
    float sourceAngle = MeasureWaveAngleAbout(tangent, edge.FaceDirectionWorld, sourceDirection);
    float receiverAngle = MeasureWaveAngleAbout(tangent, edge.FaceDirectionWorld, receiverDirection);
    if ((((sourceAngle <= 0.0f) || (sourceAngle >= (2.0f * PI))) || (receiverAngle <= 0.0f)) || (receiverAngle >= (2.0f * PI)))
    {
#line 456 "wave_utd_edge.lusl"
        return result;
    }
#line 457 "wave_utd_edge.lusl"
    float3 directionSum = sourceDirection + receiverDirection;
    float pathDifferenceWorld = pathScaleWorld * dot(directionSum, directionSum);
    UtdEdge halfPlane = LudusWaveUtdEdgeZero3();
    halfPlane.BeginWorld = edge.PointWorld;
    halfPlane.FaceDirectionsWorld[0u] = edge.FaceDirectionWorld;
    halfPlane.FaceCount = 1u;
    float2 unusedSlope;
    float2 unusedReflectionSlope;
    UtdEdgeField diffracted = ComposeUtdEdgeField(halfPlane, tangent, sourceDirection, receiverDirection, pointAlongWorld, distanceParameterWorld, pathDifferenceWorld, spreading, wavelengthWorld, false, false, unusedSlope, unusedReflectionSlope);
#line 478 "wave_utd_edge.lusl"
    float wavenumber = (2.0f * PI) / wavelengthWorld;
    result.Field = diffracted.Field;
    result.PointWorld = diffracted.PointWorld;
    result.DistanceWavenumber = wavenumber * distanceParameterWorld;
    result.PathPhase = wavenumber * pathDifferenceWorld;
    result.IsDirectVisible = abs(receiverAngle - sourceAngle) <= PI;
    result.IsValid = diffracted.IsDiffracting;
    return result;
}
#line 494 "wave_utd_edge.lusl"
bool TryMakeUtdEdge(float3 beginWorld, float3 endWorld, float3 firstOppositeWorld, float3 secondOppositeWorld, uint faceCount, out UtdEdge outEdge)
{
#line 501 "wave_utd_edge.lusl"
    outEdge = LudusWaveUtdEdgeZero3();
    if ((faceCount == 0u) || (faceCount > WAVE_UTD_MAX_EDGE_FACES))
    {
#line 503 "wave_utd_edge.lusl"
        return false;
    }
#line 504 "wave_utd_edge.lusl"
    float3 edgeWorld = endWorld - beginWorld;
    float lengthWorld = length(edgeWorld);
    if ((lengthWorld <= 0.0f) || (IsFiniteBits(lengthWorld) == false))
    {
#line 507 "wave_utd_edge.lusl"
        return false;
    }
#line 508 "wave_utd_edge.lusl"
    float3 tangent = edgeWorld / lengthWorld;
    UtdEdge preparedEdge = LudusWaveUtdEdgeZero3();
    preparedEdge.BeginWorld = beginWorld;
    preparedEdge.EndWorld = endWorld;
    preparedEdge.FaceCount = faceCount;
    for (uint face = 0u; face < faceCount; face++)
    {
        float3 offsetWorld = ((face == 0u) ? firstOppositeWorld : secondOppositeWorld) - beginWorld;
        float3 inFaceWorld = offsetWorld - (tangent * dot(offsetWorld, tangent));
        float inFaceLength = length(inFaceWorld);
        if ((inFaceLength <= 0.0f) || (IsFiniteBits(inFaceLength) == false))
        {
#line 519 "wave_utd_edge.lusl"
            return false;
        }
#line 520 "wave_utd_edge.lusl"
        preparedEdge.FaceDirectionsWorld[face] = inFaceWorld / inFaceLength;
    }
    outEdge = preparedEdge;
    return true;
}
#line 533 "wave_utd_edge.lusl"
struct WaveConnectionField
{
#line 536 "wave_utd_edge.lusl"
    float2 Field;
#line 538 "wave_utd_edge.lusl"
    float3 SourceWorld;
#line 540 "wave_utd_edge.lusl"
    float3 PropagationWorld;
    float3 ReceiverWorld;
    float WavelengthWorld;
    bool IsPlaneWave;
#line 545 "wave_utd_edge.lusl"
    uint DiffractingEdgeCount;
};
#line 549 "wave_utd_edge.lusl"
WaveConnectionField BeginWaveConnectionField(float3 sourceWorld, float3 receiverWorld, float wavelengthWorld, bool isVisible)
{
#line 552 "wave_utd_edge.lusl"
    WaveConnectionField connection = LudusWaveUtdEdgeZero4();
    connection.Field = float2((isVisible == true) ? 1.0f : 0.0f, 0.0f);
    connection.SourceWorld = sourceWorld;
    connection.ReceiverWorld = receiverWorld;
    connection.WavelengthWorld = wavelengthWorld;
    return connection;
}
#line 561 "wave_utd_edge.lusl"
WaveConnectionField BeginDistantWaveConnectionField(float3 propagationWorld, float3 receiverWorld, float wavelengthWorld, bool isVisible)
{
#line 564 "wave_utd_edge.lusl"
    WaveConnectionField connection = BeginWaveConnectionField(float3(0.0f), receiverWorld, wavelengthWorld, isVisible);
    connection.PropagationWorld = propagationWorld;
    connection.IsPlaneWave = true;
    return connection;
}
#line 573 "wave_utd_edge.lusl"
bool AddUtdEdgeToWaveConnectionField(inout WaveConnectionField inoutConnection, UtdEdge edge)
{
    UtdEdgeField diffracted = EvaluateUtdIncidentEdgeField(edge, inoutConnection.SourceWorld, inoutConnection.PropagationWorld, inoutConnection.IsPlaneWave, inoutConnection.ReceiverWorld, inoutConnection.WavelengthWorld);
#line 581 "wave_utd_edge.lusl"
    if (diffracted.IsDiffracting == false)
    {
#line 582 "wave_utd_edge.lusl"
        return false;
    }
#line 583 "wave_utd_edge.lusl"
    inoutConnection.Field += diffracted.Field;
    inoutConnection.DiffractingEdgeCount++;
    return true;
}
#line 588 "wave_utd_edge.lusl"
float GetWaveConnectionPower(WaveConnectionField connection)
{
    return dot(connection.Field, connection.Field);
}
#line 599 "wave_utd_edge.lusl"
float2 EvaluateWaveFreeSpaceField(float3 sourceWorld, float3 receiverWorld, float wavelengthWorld)
{
    float distanceWorld = length(receiverWorld - sourceWorld);
    if (((distanceWorld <= 0.0f) || (wavelengthWorld <= 0.0f)) || (IsFiniteBits(distanceWorld) == false))
    {
#line 603 "wave_utd_edge.lusl"
        return float2(0.0f);
    }
#line 604 "wave_utd_edge.lusl"
    float cycles = distanceWorld / wavelengthWorld;
    return MakeWavePhase(((-2.0f) * PI) * (cycles - floor(cycles))) / distanceWorld;
}
#line 611 "wave_utd_edge.lusl"
float2 EvaluateWaveFreeSpaceFieldDoubleFloat(float3 sourceWorld, float3 receiverWorld, float wavelengthWorld)
{
    if ((wavelengthWorld <= 0.0f) || (IsFiniteBits(wavelengthWorld) == false))
    {
#line 614 "wave_utd_edge.lusl"
        return float2(0.0f);
    }
#line 615 "wave_utd_edge.lusl"
    DoubleFloat distanceWorld = ComputeDoubleFloatDistance(sourceWorld, receiverWorld);
    float distanceF32 = RoundDoubleFloatToFloat32(distanceWorld);
    if ((distanceF32 <= 0.0f) || (IsFiniteBits(distanceF32) == false))
    {
#line 618 "wave_utd_edge.lusl"
        return float2(0.0f);
    }
#line 619 "wave_utd_edge.lusl"
    DoubleFloat cycles = ComputeDoubleFloatFractionalCycles(distanceWorld, MakeDoubleFloat(wavelengthWorld));
    Complex32 phasor = EvaluateDoubleFloatPhase(NegateDoubleFloat(cycles));
    return float2(phasor.Real, phasor.Imaginary) / distanceF32;
}
// clang-format on
