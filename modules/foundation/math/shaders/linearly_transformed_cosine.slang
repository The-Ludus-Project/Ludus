// Generated from linearly_transformed_cosine.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Linearly transformed cosines (LTCs) integrated over and sampled within convex polygons; the GPU port of
// FoundationMath's linearly_transformed_cosine.hpp with the same operations.
// Thanks to Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt, "Real-Time Polygonal-Light Shading with
// Linearly Transformed Cosines", ACM Transactions on Graphics 35(4), Article 41, 2016 (SIGGRAPH 2016),
// https://doi.org/10.1145/2897824.2925895, section 3.1 (Equation 1), Equation 3 and Algorithm 1, and to Christoph
// Peters, "BRDF Importance Sampling for Polygonal Lights", ACM Transactions on Graphics 40(4), Article 140, 2021,
// section 4.1, https://doi.org/10.1145/3450626.3459672. Implemented from the papers' text.
//
// Matrices are three float3 columns acting on column vectors, the layout of the C++ Matrix3, so the host can pass
// them without a row/column-major convention. Floats are classified on their bits because Ludus compiles Metal
// shaders with fast math.
// MIN_LINEARLY_TRANSFORMED_COSINE_DETERMINANT of the C++ header, 2^-32.
// A largest-magnitude entry with this biased exponent or above (2^127) has no normal power-of-two scale into [1, 2).
// The scale 2^(127 - e), which moves biased exponent e to 127, has biased exponent 254 - e.
// The same fields as the C++ LinearlyTransformedCosine.
// The same fields as the C++ LinearlyTransformedCosinePolygon.
// True for a positive normal value: excludes zeros, subnormals, negatives and nonfinite values.
// Make an LTC from the three columns of M^-1. Returns false, leaving the identity, for a nonfinite entry, a zero
// matrix, a largest-magnitude entry of at least 2^127, a determinant that is not positive or a scaled determinant below
// MIN_LINEARLY_TRANSFORMED_COSINE_DETERMINANT: the C++ NonFiniteInput, Degenerate and IllConditioned statuses.
// max(0, (M^-1 w).z) |M^-1| / |M^-1 w|^4, or zero.
// Density per steradian over the whole sphere; zero where (M^-1 w).z <= 0 or for an invalid direction.
// Transform a convex polygon by M^-1, clip it to z >= 0 and prepare it. Returns false for a vertex count outside
// [3, 7] or a nonfinite coordinate before or after the transform, the C++ InvalidArgument and NonFiniteInput statuses;
// an empty clip succeeds with TransformedPolygon.ProjectedSolidAngle == 0.
// The LTC's integral over the polygon, in [0, 1]; zero when the clip is empty.
// Map random numbers in [0, 1]^2 to a unit direction in the polygon distributed proportionally to the LTC. Returns
// false, leaving outDirectionTangent zero, for random numbers outside [0, 1], an empty clip or a nonfinite sample.
// p(w) divided by the polygon integral for a direction inside the polygon's solid angle; zero where (M^-1 w).z <= 0,
// for an invalid direction or an empty clip. No containment test is performed.
// Hill and Heitz's approximation of the horizon-clipped cosine integral without clipping; the port of
// TryApproximateClampedCosinePolygonIntegral and TryApproximateLinearlyTransformedCosinePolygonIntegral. Thanks to
// Stephen Hill and Eric Heitz, "Real-Time Area Lighting: a Journey from Research to Production", SIGGRAPH 2016
// Advances in Real-Time Rendering course, https://advances.realtimerendering.com/s2016/: the vector form factor (slides
// 90-93), the proxy sphere's clipped form factor max((|F|^2 + F.z) / (|F| + 1), 0) (slides 94-97 and 102) and the
// quadratic theta / sin(theta) edge fit (slide 77). Polygons entirely above the horizon use F.z; see the C++ header.
// sin^2(theta) floor (2^-23) of an obtuse edge's reciprocal; the edge's vanishing cross product scales the ratio there.
// The same fields as the C++ ApproximatePolygonIntegral.
// Returns false, leaving outIntegral empty, for a vertex count outside [3, 7] or a nonfinite coordinate, the C++
// InvalidArgument and NonFiniteInput statuses; a polygon whose plane contains the origin succeeds with zero outputs.
// Transform by M^-1 and approximate there; the same failures as TryApproximateClampedCosinePolygonIntegral, plus a
// nonfinite transformed coordinate.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "projected_solid_angle.slang"
typealias LudusLinearlyTransformedCosineArray141 = float2[8];
typealias LudusLinearlyTransformedCosineArray142 = uint[8];
typealias LudusLinearlyTransformedCosineArray143 = float[8];
typealias LudusLinearlyTransformedCosineArray145 = float3[3];
LudusLinearlyTransformedCosineArray141 LudusLinearlyTransformedCosineZero0()
{
    LudusLinearlyTransformedCosineArray141 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = float2(0.0f);
    }
    return value;
}
LudusLinearlyTransformedCosineArray142 LudusLinearlyTransformedCosineZero1()
{
    LudusLinearlyTransformedCosineArray142 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
LudusLinearlyTransformedCosineArray143 LudusLinearlyTransformedCosineZero2()
{
    LudusLinearlyTransformedCosineArray143 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = 0.0f;
    }
    return value;
}
ProjectedSolidAnglePolygon LudusLinearlyTransformedCosineZero3()
{
    ProjectedSolidAnglePolygon value;
    value.VerticesXy = LudusLinearlyTransformedCosineZero0();
    value.Ellipses = LudusLinearlyTransformedCosineZero0();
    value.EllipseKinds = LudusLinearlyTransformedCosineZero1();
    value.InnerEllipse0 = float2(0.0f);
    value.IsCentralCase = false;
    value.SectorProjectedSolidAngles = LudusLinearlyTransformedCosineZero2();
    value.ProjectedSolidAngle = 0.0f;
    value.VertexCount = 0u;
    value.IsMirrored = false;
    return value;
}
LudusLinearlyTransformedCosineArray145 LudusLinearlyTransformedCosineZero4()
{
    LudusLinearlyTransformedCosineArray145 value;
    for (uint i = 0u; i < 3u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
LinearlyTransformedCosine LudusLinearlyTransformedCosineZero5()
{
    LinearlyTransformedCosine value;
    value.InverseTransform = LudusLinearlyTransformedCosineZero4();
    value.Transform = LudusLinearlyTransformedCosineZero4();
    value.InverseDeterminant = 0.0f;
    return value;
}
LinearlyTransformedCosinePolygon LudusLinearlyTransformedCosineZero6()
{
    LinearlyTransformedCosinePolygon value;
    value.TransformedPolygon = LudusLinearlyTransformedCosineZero3();
    value.Distribution = LudusLinearlyTransformedCosineZero5();
    return value;
}
#line 10 "projected_solid_angle.luslh"
static const uint LudusLinearlyTransformedCosineINPUTCapacity = 7u;
static const uint LudusLinearlyTransformedCosineCLIPPEDCapacity = 8u;
#line 4 "linearly_transformed_cosine.lusl"
static const uint LTC_COLUMNS = 3u;
#line 19 "linearly_transformed_cosine.lusl"
static const float MIN_LINEARLY_TRANSFORMED_COSINE_DETERMINANT = 2.3283064365386963e-10f;
static const uint LINEARLY_TRANSFORMED_COSINE_MANTISSA_BIT_COUNT = 23u;
static const uint LINEARLY_TRANSFORMED_COSINE_SMALLEST_NORMAL_BITS = 8388608u;
#line 23 "linearly_transformed_cosine.lusl"
static const uint LINEARLY_TRANSFORMED_COSINE_MAX_SCALABLE_EXPONENT = 253u;
#line 25 "linearly_transformed_cosine.lusl"
static const uint LINEARLY_TRANSFORMED_COSINE_TWICE_EXPONENT_BIAS = 254u;
#line 28 "linearly_transformed_cosine.lusl"
struct LinearlyTransformedCosine
{
#line 31 "linearly_transformed_cosine.lusl"
    float3 InverseTransform[3];
#line 33 "linearly_transformed_cosine.lusl"
    float3 Transform[3];
    float InverseDeterminant;
};
#line 38 "linearly_transformed_cosine.lusl"
struct LinearlyTransformedCosinePolygon
{
    ProjectedSolidAnglePolygon TransformedPolygon;
    LinearlyTransformedCosine Distribution;
};
#line 44 "linearly_transformed_cosine.lusl"
float3 MultiplyColumns(float3 columns[3], float3 value)
{
    return ((columns[0u] * value.x) + (columns[1u] * value.y)) + (columns[2u] * value.z);
}
#line 49 "linearly_transformed_cosine.lusl"
bool IsPositiveNormalBits(float value)
{
    uint bits = asuint(value);
    return (bits >= LINEARLY_TRANSFORMED_COSINE_SMALLEST_NORMAL_BITS) && (bits < FLOAT_EXPONENT_BITS);
}
float GetLargestMagnitude(float3 value)
{
    return max(abs(value.x), max(abs(value.y), abs(value.z)));
}
LinearlyTransformedCosine MakeIdentityLinearlyTransformedCosine()
{
    LinearlyTransformedCosine result;
    result.InverseTransform[0u] = float3(1.0f, 0.0f, 0.0f);
    result.InverseTransform[1u] = float3(0.0f, 1.0f, 0.0f);
    result.InverseTransform[2u] = float3(0.0f, 0.0f, 1.0f);
    result.Transform = result.InverseTransform;
    result.InverseDeterminant = 1.0f;
    return result;
}
#line 71 "linearly_transformed_cosine.lusl"
bool TryMakeLinearlyTransformedCosine(float3 inverseTransform[3], out LinearlyTransformedCosine outDistribution)
{
    outDistribution = MakeIdentityLinearlyTransformedCosine();
    if (((IsFiniteBits(inverseTransform[0u]) == false) || (IsFiniteBits(inverseTransform[1u]) == false)) || (IsFiniteBits(inverseTransform[2u]) == false))
    {
#line 77 "linearly_transformed_cosine.lusl"
        return false;
    }
    float largestMagnitude = max(GetLargestMagnitude(inverseTransform[0u]), max(GetLargestMagnitude(inverseTransform[1u]), GetLargestMagnitude(inverseTransform[2u])));
#line 82 "linearly_transformed_cosine.lusl"
    uint biasedExponent = (asuint(largestMagnitude) & FLOAT_EXPONENT_BITS) >> LINEARLY_TRANSFORMED_COSINE_MANTISSA_BIT_COUNT;
#line 84 "linearly_transformed_cosine.lusl"
    if ((biasedExponent == 0u) || (biasedExponent > LINEARLY_TRANSFORMED_COSINE_MAX_SCALABLE_EXPONENT))
    {
        return false;
    }
    float scale = asfloat((LINEARLY_TRANSFORMED_COSINE_TWICE_EXPONENT_BIAS - biasedExponent) << LINEARLY_TRANSFORMED_COSINE_MANTISSA_BIT_COUNT);
#line 90 "linearly_transformed_cosine.lusl"
    LinearlyTransformedCosine result;
    result.InverseTransform[0u] = inverseTransform[0u] * scale;
    result.InverseTransform[1u] = inverseTransform[1u] * scale;
    result.InverseTransform[2u] = inverseTransform[2u] * scale;
    float3 row0 = cross(result.InverseTransform[1u], result.InverseTransform[2u]);
    float3 row1 = cross(result.InverseTransform[2u], result.InverseTransform[0u]);
    float3 row2 = cross(result.InverseTransform[0u], result.InverseTransform[1u]);
    float determinant = dot(result.InverseTransform[0u], row0);
    if (((determinant > 0.0f) == false) || (determinant < MIN_LINEARLY_TRANSFORMED_COSINE_DETERMINANT))
    {
        return false;
    }
#line 103 "linearly_transformed_cosine.lusl"
    result.Transform[0u] = float3(row0.x, row1.x, row2.x);
    result.Transform[1u] = float3(row0.y, row1.y, row2.y);
    result.Transform[2u] = float3(row0.z, row1.z, row2.z);
    result.InverseDeterminant = determinant;
    outDistribution = result;
    return true;
}
#line 111 "linearly_transformed_cosine.lusl"
float EvaluateLinearlyTransformedCosineJacobian(LinearlyTransformedCosine distribution, float3 directionTangent)
{
    if (IsFiniteBits(directionTangent) == false)
    {
        return 0.0f;
    }
    float3 cosineDirection = MultiplyColumns(distribution.InverseTransform, directionTangent);
    float lengthSquared = dot(cosineDirection, cosineDirection);
    if (((cosineDirection.z > 0.0f) == false) || (IsPositiveNormalBits(lengthSquared) == false))
    {
        return 0.0f;
    }
    float inverseLength = 1.0f / sqrt(lengthSquared);
    float cosine = cosineDirection.z * inverseLength;
    float result = cosine * (distribution.InverseDeterminant * ((inverseLength * inverseLength) * inverseLength));
    return (IsFiniteBits(result) == true) ? result : 0.0f;
}
#line 129 "linearly_transformed_cosine.lusl"
float EvaluateLinearlyTransformedCosine(LinearlyTransformedCosine distribution, float3 directionTangent)
{
    return EvaluateLinearlyTransformedCosineJacobian(distribution, directionTangent) / PI;
}
#line 136 "linearly_transformed_cosine.lusl"
bool TryPrepareLinearlyTransformedCosinePolygon(ProjectedPolygonInput polygon, LinearlyTransformedCosine distribution, out LinearlyTransformedCosinePolygon outPolygon)
{
#line 140 "linearly_transformed_cosine.lusl"
    outPolygon = LudusLinearlyTransformedCosineZero6();
    outPolygon.TransformedPolygon = MakeEmptyProjectedSolidAnglePolygon(false);
    outPolygon.Distribution = distribution;
    if ((polygon.VertexCount < 3u) || (polygon.VertexCount > LudusLinearlyTransformedCosineINPUTCapacity))
    {
        return false;
    }
    ProjectedPolygonInput transformed;
    transformed.VertexCount = polygon.VertexCount;
    [unroll]
    for (uint i = 0u; i < LudusLinearlyTransformedCosineINPUTCapacity; i++)
    {
#line 151 "linearly_transformed_cosine.lusl"
        if ((i < polygon.VertexCount) && (IsFiniteBits(polygon.PositionsTangent[i]) == false))
        {
            return false;
        }
        transformed.PositionsTangent[i] = MultiplyColumns(distribution.InverseTransform, polygon.PositionsTangent[i]);
    }
    return TryPrepareProjectedSolidAnglePolygon(transformed, outPolygon.TransformedPolygon);
}
#line 160 "linearly_transformed_cosine.lusl"
float GetLinearlyTransformedCosinePolygonIntegral(LinearlyTransformedCosinePolygon polygon)
{
    return polygon.TransformedPolygon.ProjectedSolidAngle / PI;
}
#line 166 "linearly_transformed_cosine.lusl"
bool TrySampleLinearlyTransformedCosinePolygon(LinearlyTransformedCosinePolygon polygon, float2 randomNumbers, out float3 outDirectionTangent)
{
#line 170 "linearly_transformed_cosine.lusl"
    outDirectionTangent = float3(0.0f);
    float3 cosineDirection;
    if (TrySampleProjectedSolidAnglePolygon(polygon.TransformedPolygon, randomNumbers, cosineDirection) == false)
    {
        return false;
    }
    float3 direction = MultiplyColumns(polygon.Distribution.Transform, cosineDirection);
    float lengthSquared = dot(direction, direction);
    if (IsPositiveNormalBits(lengthSquared) == false)
    {
        return false;
    }
    float3 result = direction * (1.0f / sqrt(lengthSquared));
    if (IsFiniteBits(result) == false)
    {
        return false;
    }
    outDirectionTangent = result;
    return true;
}
#line 192 "linearly_transformed_cosine.lusl"
float EvaluateLinearlyTransformedCosinePolygonDensity(LinearlyTransformedCosinePolygon polygon, float3 directionTangent)
{
    float projectedSolidAngle = polygon.TransformedPolygon.ProjectedSolidAngle;
    if ((projectedSolidAngle > 0.0f) == false)
    {
        return 0.0f;
    }
    float result = EvaluateLinearlyTransformedCosineJacobian(polygon.Distribution, directionTangent) / projectedSolidAngle;
#line 201 "linearly_transformed_cosine.lusl"
    return (IsFiniteBits(result) == true) ? result : 0.0f;
}
#line 210 "linearly_transformed_cosine.lusl"
static const float APPROXIMATE_EDGE_RATIO_FIT_CONSTANT = 1.5708f;
static const float APPROXIMATE_EDGE_RATIO_FIT_LINEAR = -0.879406f;
static const float APPROXIMATE_EDGE_RATIO_FIT_QUADRATIC = 0.308609f;
#line 214 "linearly_transformed_cosine.lusl"
static const float APPROXIMATE_EDGE_MIN_SINE_SQUARED = 1.1920928955078125e-7f;
#line 217 "linearly_transformed_cosine.lusl"
struct ApproximatePolygonIntegral
{
#line 220 "linearly_transformed_cosine.lusl"
    float3 VectorFormFactor;
#line 222 "linearly_transformed_cosine.lusl"
    float Integral;
#line 224 "linearly_transformed_cosine.lusl"
    float UnitTripleProduct;
};
#line 227 "linearly_transformed_cosine.lusl"
ApproximatePolygonIntegral MakeEmptyApproximatePolygonIntegral()
{
    ApproximatePolygonIntegral result;
    result.VectorFormFactor = float3(0.0f);
    result.Integral = 0.0f;
    result.UnitTripleProduct = 0.0f;
    return result;
}
float3 NormalizeApproximateVertexDirection(float3 positionTangent)
{
    float lengthSquared = dot(positionTangent, positionTangent);
    if (IsPositiveNormalBits(lengthSquared) == false)
    {
        return float3(0.0f);
    }
    return positionTangent * (1.0f / sqrt(lengthSquared));
}
float3 IntegrateApproximateEdge(float3 direction0, float3 direction1)
{
    float cosine = dot(direction0, direction1);
    float magnitude = abs(cosine);
    float ratio = APPROXIMATE_EDGE_RATIO_FIT_CONSTANT + ((APPROXIMATE_EDGE_RATIO_FIT_LINEAR + (APPROXIMATE_EDGE_RATIO_FIT_QUADRATIC * magnitude)) * magnitude);
#line 250 "linearly_transformed_cosine.lusl"
    if (cosine < 0.0f)
    {
        ratio = (PI / sqrt(max(1.0f - (cosine * cosine), APPROXIMATE_EDGE_MIN_SINE_SQUARED))) - ratio;
    }
    return cross(direction0, direction1) * ratio;
}
#line 258 "linearly_transformed_cosine.lusl"
bool TryApproximateClampedCosinePolygonIntegral(ProjectedPolygonInput polygon, out ApproximatePolygonIntegral outIntegral)
{
#line 261 "linearly_transformed_cosine.lusl"
    outIntegral = MakeEmptyApproximatePolygonIntegral();
    if ((polygon.VertexCount < 3u) || (polygon.VertexCount > LudusLinearlyTransformedCosineINPUTCapacity))
    {
        return false;
    }
    float largestMagnitude = 0.0f;
    [unroll]
    for (uint i = 0u; i < LudusLinearlyTransformedCosineINPUTCapacity; i++)
    {
#line 269 "linearly_transformed_cosine.lusl"
        if (i < polygon.VertexCount)
        {
            if (IsFiniteBits(polygon.PositionsTangent[i]) == false)
            {
                return false;
            }
            largestMagnitude = max(largestMagnitude, GetLargestMagnitude(polygon.PositionsTangent[i]));
        }
    }
    if ((largestMagnitude > 0.0f) == false)
    {
        return true;
    }
    float3 directions[7];
    bool hasVertexAboveHorizon = false;
    bool hasVertexBelowHorizon = false;
    [unroll]
    for (uint i = 0u; i < LudusLinearlyTransformedCosineINPUTCapacity; i++)
    {
#line 287 "linearly_transformed_cosine.lusl"
        directions[i] = float3(0.0f);
        if (i < polygon.VertexCount)
        {
            directions[i] = NormalizeApproximateVertexDirection(polygon.PositionsTangent[i] / largestMagnitude);
            hasVertexAboveHorizon = (hasVertexAboveHorizon == true) || (directions[i].z > 0.0f);
            hasVertexBelowHorizon = (hasVertexBelowHorizon == true) || (directions[i].z < 0.0f);
        }
    }
    float tripleProduct = dot(directions[0u], cross(directions[1u], directions[2u]));
    if (((tripleProduct > 0.0f) || (tripleProduct < 0.0f)) == false)
    {
        return true;
    }
    float3 vectorFormFactor = float3(0.0f);
    [unroll]
    for (uint i = 0u; i < LudusLinearlyTransformedCosineINPUTCapacity; i++)
    {
#line 303 "linearly_transformed_cosine.lusl"
        if (i < polygon.VertexCount)
        {
            vectorFormFactor += IntegrateApproximateEdge(directions[i], directions[((i + 1u) < polygon.VertexCount) ? (i + 1u) : 0u]);
        }
    }
#line 309 "linearly_transformed_cosine.lusl"
    ApproximatePolygonIntegral result = MakeEmptyApproximatePolygonIntegral();
    result.VectorFormFactor = vectorFormFactor * ((tripleProduct > 0.0f) ? (0.5f / PI) : ((-0.5f) / PI));
    result.UnitTripleProduct = abs(tripleProduct);
    if ((hasVertexAboveHorizon == true) && (hasVertexBelowHorizon == false))
    {
        result.Integral = min(max(result.VectorFormFactor.z, 0.0f), 1.0f);
    }
    else
    {
#line 316 "linearly_transformed_cosine.lusl"
        if (hasVertexAboveHorizon == true)
        {
            float length = sqrt(dot(result.VectorFormFactor, result.VectorFormFactor));
            result.Integral = min(max(((length * length) + result.VectorFormFactor.z) / (length + 1.0f), 0.0f), 1.0f);
        }
    }
#line 321 "linearly_transformed_cosine.lusl"
    outIntegral = result;
    return true;
}
#line 326 "linearly_transformed_cosine.lusl"
bool TryApproximateLinearlyTransformedCosinePolygonIntegral(ProjectedPolygonInput polygon, LinearlyTransformedCosine distribution, out ApproximatePolygonIntegral outIntegral)
{
#line 330 "linearly_transformed_cosine.lusl"
    outIntegral = MakeEmptyApproximatePolygonIntegral();
    if ((polygon.VertexCount < 3u) || (polygon.VertexCount > LudusLinearlyTransformedCosineINPUTCapacity))
    {
        return false;
    }
    ProjectedPolygonInput transformed;
    transformed.VertexCount = polygon.VertexCount;
    [unroll]
    for (uint i = 0u; i < LudusLinearlyTransformedCosineINPUTCapacity; i++)
    {
#line 339 "linearly_transformed_cosine.lusl"
        if ((i < polygon.VertexCount) && (IsFiniteBits(polygon.PositionsTangent[i]) == false))
        {
            return false;
        }
        transformed.PositionsTangent[i] = MultiplyColumns(distribution.InverseTransform, polygon.PositionsTangent[i]);
    }
    return TryApproximateClampedCosinePolygonIntegral(transformed, outIntegral);
}
// clang-format on
