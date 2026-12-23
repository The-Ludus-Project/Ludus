// Generated from projected_solid_angle.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Projected solid angle sampling of convex polygonal lights; the GPU port of
// FoundationMath's projected_solid_angle.hpp with the same operations and fused
// multiply-adds. Thanks to Christoph Peters, "BRDF Importance Sampling for
// Polygonal Lights", ACM Transactions on Graphics 40(4), Article 140, 2021,
// section 3 and supplement sections A.1-A.7, https://doi.org/10.1145/3450626.3459672.
// Ported from the author's polygon_sampling.glsl under the three-clause BSD
// license (the author also offers the GPLv3):
//
//   Copyright (C) 2021, Christoph Peters, Karlsruhe Institute of Technology
//
//   Redistribution and use in source and binary forms, with or without
//   modification, are permitted provided that the following conditions are met:
//
//   1. Redistributions of source code must retain the above copyright notice,
//      this list of conditions and the following disclaimer.
//
//   2. Redistributions in binary form must reproduce the above copyright
//      notice, this list of conditions and the following disclaimer in the
//      documentation and/or other materials provided with the distribution.
//
//   3. Neither the name of the copyright holder nor the names of its
//      contributors may be used to endorse or promote products derived from
//      this software without specific prior written permission.
//
//   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
//   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
//   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
//   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
//   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
//   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
//   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
//   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
//   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
//   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
//   POSSIBILITY OF SUCH DAMAGE.
//
// Departures from that file, none of which changes the sampled distribution:
// ellipse kinds are explicit instead of the sign bit and infinity encodings, the
// [0, pi] arctangent never divides by zero and finiteness is tested on bit
// patterns, because Ludus compiles Metal shaders with fast math and WGSL does not
// guarantee infinities, NaNs or signed zeros; that arctangent is math.slang's
// ComputeArctangent, not the backend's atan; sector selection skips sectors
// without area; the iteration uses an exact reciprocal; horizon clipping is an
// independent implementation. See the FoundationMath module page. Loops keep
// compile-time bounds and unroll, so array indices stay constant on GPUs (paper
// section 3.7). Kahan's difference of products relies on fma being fused;
// targets that evaluate fma unfused keep the algorithm but lose its 1.5 ulp bound.
// ProjectedEllipseKind values of the C++ header.
// The ellipses bounding one sector: an inner one (or none in the central case) and an outer one.
// a * b - c * d with Kahan's algorithm.
// The angle in [0, pi] of the direction (x, y) with y >= 0: positive_atan(y / x) without dividing by zero.
// Areas are differences of these angles, so the arctangent must not depend on the backend's atan precision.
// The entries Xx, Xy, Yx, Yy of a 2x2 matrix whose quadratic form w^T M w is solved for w.
// A nonzero root of w^T M w = 0 that depends continuously on M (Blinn 2006).
// Ellipse vector u = n_xy / n_z for the great circle through two vertices and its kind (supplement A.7,
// Algorithm 1); a degenerate edge returns a zero vector.
// Swap two vertices with their ellipses when the shorter path from left to right is clockwise. Equal angles put a
// degenerate ellipse first (supplement A.2, rule 3). Callers pass compile-time indices.
// Counterclockwise sort of the bitonic vertex sequence with the sorting networks of supplement A.6.
// Advance the inner/outer pairing to sector i (paper section 3.7).
// Uniform sample of the area between two ellipses within one sector (supplement A.7, Algorithm 3).
// Clip to z >= 0, keeping vertices on the horizon once. Returns the vertex count, zero when fewer than three remain.
// Clip in the receiver frame before an LTC transform. Matches the C++ API; failure preserves output.
// Integrate cosine over a convex polygon without constructing importance-sampling state.
// Thanks to Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt,
// "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", TOG 35(4),
// Article 41 (2016), section 3 and Algorithm 1, https://doi.org/10.1145/2897824.2925895.
// The spherical edge vector area is half the sum of edge angle times unit edge normal.
// Clip first; abs preserves the sampling API's winding-independent polygon contract.
// Raster-only approximation of the same spherical edge integral credited above.
// Inputs must be unit directions or zero, as produced by NormalizeProjectedDirection.
// Fit acos(x)/sqrt(1-x*x), with its limit 1 at x=1, at ten Chebyshev nodes
// x=(1+cos(pi*(j+0.5)/10))/2; a DCT then conversion to powers of x gives
// these independently generated coefficients. A 100001-point float64 sweep
// measures <2e-8 absolute ratio error on [0,1]; GPU tests allow 2e-6 radians
// in the signed edge term, including float32 normalization and obtuse edges.
// For negative cosine use angle(-x)=PI-angle(x), keeping the measured cross
// length rather than sqrt(1-dot*dot) near opposite directions. Exact sampling,
// reference transport and the independent CPU oracle keep the atan2 path.
// Returns steradians projected onto +z, in [0, PI]; invalid or empty inputs return zero.
// Fast triangle case for raster area lights. Horizon crossings use the same streamed clip.
// Clip and prepare a polygon. Returns false for a vertex count outside [3, 7] or a nonfinite coordinate, the C++
// InvalidArgument and NonFiniteInput statuses; an empty or edge-on polygon succeeds with ProjectedSolidAngle == 0.
// Map random numbers in [0, 1]^2 to a unit direction uniform in projected solid angle. Returns false, leaving
// outDirectionTangent zero, for random numbers outside [0, 1], an empty polygon or a nonfinite sample.
// cos(theta) / ProjectedSolidAngle for a direction inside the polygon's solid angle; zero below the horizon, for a
// nonfinite direction or an empty polygon. No containment test is performed.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
typealias LudusProjectedSolidAngleArray139 = float3[7];
typealias LudusProjectedSolidAngleArray145 = float3[8];
LudusProjectedSolidAngleArray145 LudusProjectedSolidAngleZero0()
{
    LudusProjectedSolidAngleArray145 value;
    for (uint i = 0u; i < 8u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
LudusProjectedSolidAngleArray139 LudusProjectedSolidAngleZero1()
{
    LudusProjectedSolidAngleArray139 value;
    for (uint i = 0u; i < 7u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
ProjectedPolygonInput LudusProjectedSolidAngleZero2()
{
    ProjectedPolygonInput value;
    value.PositionsTangent = LudusProjectedSolidAngleZero1();
    value.VertexCount = 0u;
    return value;
}
#line 10 "projected_solid_angle.luslh"
static const uint MAX_PROJECTED_POLYGON_INPUT_VERTICES = 7u;
static const uint MAX_PROJECTED_POLYGON_VERTICES = 8u;
#line 18 "projected_solid_angle.luslh"
struct ProjectedPolygonInput
{
    float3 PositionsTangent[7];
    uint VertexCount;
};
#line 25 "projected_solid_angle.luslh"
struct ProjectedSolidAnglePolygon
{
    float2 VerticesXy[8];
    float2 Ellipses[8];
    uint EllipseKinds[8];
    float2 InnerEllipse0;
    bool IsCentralCase;
    float SectorProjectedSolidAngles[8];
    float ProjectedSolidAngle;
    uint VertexCount;
    bool IsMirrored;
};
#line 54 "projected_solid_angle.lusl"
static const uint PROJECTED_POLYGON_ITERATION_COUNT = 2u;
static const float PROJECTED_POLYGON_ITERATION_BOUNDARY_TOLERANCE = 1.0e-5f;
#line 57 "projected_solid_angle.lusl"
static const uint PROJECTED_ELLIPSE_OUTER = 0u;
static const uint PROJECTED_ELLIPSE_INNER = 1u;
static const uint PROJECTED_ELLIPSE_DEGENERATE = 2u;
#line 62 "projected_solid_angle.lusl"
struct SectorEllipses
{
    float2 Inner;
    float2 Outer;
    uint OuterKind;
};
#line 70 "projected_solid_angle.lusl"
float ComputeDifferenceOfProducts(float a, float b, float c, float d)
{
    float product = c * d;
    float error = fma(c, d, -product);
    float result = fma(a, b, -product);
    return result - error;
}
float3 ComputeStableCross(float3 left, float3 right)
{
    return float3(ComputeDifferenceOfProducts(left.y, right.z, left.z, right.y), ComputeDifferenceOfProducts(left.z, right.x, left.x, right.z), ComputeDifferenceOfProducts(left.x, right.y, left.y, right.x));
}
#line 83 "projected_solid_angle.lusl"
float2 Rotate90(float2 value)
{
    return float2(-value.y, value.x);
}
float2 TransformByEllipse(float2 ellipse, float2 point)
{
    float projection = dot(ellipse, point);
    return float2(fma(projection, ellipse.x, point.x), fma(projection, ellipse.y, point.y));
}
float GetEllipseDeterminant(float2 ellipse)
{
    return fma(ellipse.x, ellipse.x, fma(ellipse.y, ellipse.y, 1.0f));
}
float GetEllipseReciprocalSquareRootDeterminant(float2 ellipse)
{
    return 1.0f / sqrt(GetEllipseDeterminant(ellipse));
}
float GetEllipseDirectionFactorReciprocalSquare(float2 ellipse, float2 direction)
{
    float ellipseDotDirection = dot(ellipse, direction);
    float directionDotDirection = dot(direction, direction);
    return fma(ellipseDotDirection, ellipseDotDirection, directionDotDirection);
}
float GetEllipseDirectionFactor(float2 ellipse, float2 direction)
{
    return 1.0f / sqrt(GetEllipseDirectionFactorReciprocalSquare(ellipse, direction));
}
float GetEllipseNormalizedDirectionFactor(float2 ellipse, float2 normalizedDirection)
{
    float ellipseDotDirection = dot(ellipse, normalizedDirection);
    return 1.0f / sqrt(fma(ellipseDotDirection, ellipseDotDirection, 1.0f));
}
#line 117 "projected_solid_angle.lusl"
float ComputeSectorAngle(float y, float x)
{
    if (x > 0.0f)
    {
        return ComputeArctangent(y / x);
    }
    if (x < 0.0f)
    {
        return ComputeArctangent(y / x) + PI;
    }
    return (y > 0.0f) ? (0.5f * PI) : 0.0f;
}
float ComputeAreaBetweenEllipsesFromAngles(float innerReciprocalSquareRootDeterminant, float innerAngle, float outerReciprocalSquareRootDeterminant, float outerAngle)
{
#line 134 "projected_solid_angle.lusl"
    float innerArea = innerReciprocalSquareRootDeterminant * innerAngle;
    float result = fma(outerReciprocalSquareRootDeterminant, outerAngle, -innerArea);
    return (result > 0.0f) ? (0.5f * result) : 0.0f;
}
float ComputeAreaBetweenEllipsesInSector(float2 innerEllipse, float2 outerEllipse, float2 direction0, float2 direction1)
{
    float innerReciprocalSquareRootDeterminant = GetEllipseReciprocalSquareRootDeterminant(innerEllipse);
    float outerReciprocalSquareRootDeterminant = GetEllipseReciprocalSquareRootDeterminant(outerEllipse);
    float directionDeterminant = max(0.0f, dot(direction1, Rotate90(direction0)));
    float innerDot = innerReciprocalSquareRootDeterminant * dot(direction0, TransformByEllipse(innerEllipse, direction1));
#line 145 "projected_solid_angle.lusl"
    float outerDot = outerReciprocalSquareRootDeterminant * dot(direction0, TransformByEllipse(outerEllipse, direction1));
#line 147 "projected_solid_angle.lusl"
    return ComputeAreaBetweenEllipsesFromAngles(innerReciprocalSquareRootDeterminant, ComputeSectorAngle(directionDeterminant, innerDot), outerReciprocalSquareRootDeterminant, ComputeSectorAngle(directionDeterminant, outerDot));
}
#line 152 "projected_solid_angle.lusl"
float ComputeEllipseAreaInSector(float2 ellipse, float2 direction0, float2 direction1)
{
    float reciprocalSquareRootDeterminant = GetEllipseReciprocalSquareRootDeterminant(ellipse);
    float directionDeterminant = max(0.0f, dot(direction1, Rotate90(direction0)));
    float ellipseDot = reciprocalSquareRootDeterminant * dot(direction0, TransformByEllipse(ellipse, direction1));
    return (0.5f * reciprocalSquareRootDeterminant) * ComputeSectorAngle(directionDeterminant, ellipseDot);
}
float MixWithMultiplyAdd(float x, float y, float t)
{
    return fma(t, y, fma(-t, x, x));
}
float ComputeDeterminant(float2 column0, float2 column1)
{
    return (column0.x * column1.y) - (column1.x * column0.y);
}
#line 168 "projected_solid_angle.lusl"
float4 MakeOuterProduct(float2 left, float2 right)
{
    return float4(left.x * right.x, left.x * right.y, left.y * right.x, left.y * right.y);
}
#line 173 "projected_solid_angle.lusl"
float2 SolveHomogeneousQuadratic(float4 quadratic)
{
    float coefficient = 0.5f * (quadratic.z + quadratic.y);
    float discriminantSquareRoot = sqrt(max(0.0f, (coefficient * coefficient) - (quadratic.x * quadratic.w)));
    float scaledRoot = abs(coefficient) + discriminantSquareRoot;
    return (coefficient >= 0.0f) ? float2(scaledRoot, -quadratic.x) : float2(quadratic.w, scaledRoot);
}
float2 NormalizeApproximatelyAndFlip(float2 value, float2 semiCircle)
{
    float norm = abs(value.x) + abs(value.y);
    float scaling = (norm > 0.0f) ? (1.0f / norm) : 1.0f;
    scaling = (dot(value, semiCircle) >= 0.0f) ? scaling : (-scaling);
    return value * scaling;
}
#line 189 "projected_solid_angle.lusl"
float2 MakeEllipseFromEdge(float3 vertex0, float3 vertex1, out uint outKind)
{
    float3 normal = ComputeStableCross(vertex0, vertex1);
    if (normal.z == 0.0f)
    {
        outKind = PROJECTED_ELLIPSE_DEGENERATE;
        return float2(0.0f);
    }
    outKind = (normal.z < 0.0f) ? PROJECTED_ELLIPSE_INNER : PROJECTED_ELLIPSE_OUTER;
    return normal.xy * (1.0f / normal.z);
}
#line 202 "projected_solid_angle.lusl"
void CompareAndSwap(inout ProjectedSolidAnglePolygon inoutPolygon, uint left, uint right)
{
    float2 leftVertex = inoutPolygon.VerticesXy[left];
    float2 rightVertex = inoutPolygon.VerticesXy[right];
    float normalZ = ComputeDifferenceOfProducts(leftVertex.x, -rightVertex.y, leftVertex.y, -rightVertex.x);
    bool shouldSwap = (normalZ == 0.0f) ? (inoutPolygon.EllipseKinds[right] == PROJECTED_ELLIPSE_DEGENERATE) : (normalZ > 0.0f);
    float2 leftEllipse = inoutPolygon.Ellipses[left];
    float2 rightEllipse = inoutPolygon.Ellipses[right];
    uint leftKind = inoutPolygon.EllipseKinds[left];
    uint rightKind = inoutPolygon.EllipseKinds[right];
    inoutPolygon.VerticesXy[left] = (shouldSwap == true) ? rightVertex : leftVertex;
    inoutPolygon.VerticesXy[right] = (shouldSwap == true) ? leftVertex : rightVertex;
    inoutPolygon.Ellipses[left] = (shouldSwap == true) ? rightEllipse : leftEllipse;
    inoutPolygon.Ellipses[right] = (shouldSwap == true) ? leftEllipse : rightEllipse;
    inoutPolygon.EllipseKinds[left] = (shouldSwap == true) ? rightKind : leftKind;
    inoutPolygon.EllipseKinds[right] = (shouldSwap == true) ? leftKind : rightKind;
}
#line 220 "projected_solid_angle.lusl"
void SortConvexPolygonVertices(inout ProjectedSolidAnglePolygon inoutPolygon)
{
    uint count = inoutPolygon.VertexCount;
    if (count == 3u)
    {
        CompareAndSwap(inoutPolygon, 1u, 2u);
    }
    else
    {
#line 227 "projected_solid_angle.lusl"
        if (count == 4u)
        {
            CompareAndSwap(inoutPolygon, 1u, 3u);
        }
        else
        {
#line 231 "projected_solid_angle.lusl"
            if (count == 5u)
            {
                CompareAndSwap(inoutPolygon, 2u, 4u);
                CompareAndSwap(inoutPolygon, 1u, 3u);
                CompareAndSwap(inoutPolygon, 1u, 2u);
                CompareAndSwap(inoutPolygon, 0u, 3u);
                CompareAndSwap(inoutPolygon, 3u, 4u);
            }
            else
            {
#line 239 "projected_solid_angle.lusl"
                if (count == 6u)
                {
                    CompareAndSwap(inoutPolygon, 3u, 5u);
                    CompareAndSwap(inoutPolygon, 2u, 4u);
                    CompareAndSwap(inoutPolygon, 1u, 5u);
                    CompareAndSwap(inoutPolygon, 0u, 4u);
                    CompareAndSwap(inoutPolygon, 4u, 5u);
                    CompareAndSwap(inoutPolygon, 1u, 3u);
                }
                else
                {
#line 248 "projected_solid_angle.lusl"
                    if (count == 7u)
                    {
                        CompareAndSwap(inoutPolygon, 2u, 5u);
                        CompareAndSwap(inoutPolygon, 1u, 6u);
                        CompareAndSwap(inoutPolygon, 5u, 6u);
                        CompareAndSwap(inoutPolygon, 3u, 4u);
                        CompareAndSwap(inoutPolygon, 0u, 4u);
                        CompareAndSwap(inoutPolygon, 4u, 6u);
                        CompareAndSwap(inoutPolygon, 1u, 3u);
                        CompareAndSwap(inoutPolygon, 3u, 5u);
                        CompareAndSwap(inoutPolygon, 4u, 5u);
                    }
                    else
                    {
#line 260 "projected_solid_angle.lusl"
                        if (count == 8u)
                        {
                            CompareAndSwap(inoutPolygon, 2u, 6u);
                            CompareAndSwap(inoutPolygon, 3u, 7u);
                            CompareAndSwap(inoutPolygon, 1u, 5u);
                            CompareAndSwap(inoutPolygon, 0u, 4u);
                            CompareAndSwap(inoutPolygon, 4u, 6u);
                            CompareAndSwap(inoutPolygon, 5u, 7u);
                            CompareAndSwap(inoutPolygon, 6u, 7u);
                            CompareAndSwap(inoutPolygon, 4u, 5u);
                            CompareAndSwap(inoutPolygon, 1u, 3u);
                        }
                    }
                }
            }
        }
    }
#line 272 "projected_solid_angle.lusl"
    CompareAndSwap(inoutPolygon, 0u, 2u);
    if (count >= 4u)
    {
        CompareAndSwap(inoutPolygon, 2u, 3u);
    }
    CompareAndSwap(inoutPolygon, 0u, 1u);
}
#line 280 "projected_solid_angle.lusl"
void AdvanceSectorEllipses(ProjectedSolidAnglePolygon polygon, uint i, inout SectorEllipses inoutEllipses)
{
    if (i == 0u)
    {
        inoutEllipses.Inner = polygon.InnerEllipse0;
        inoutEllipses.Outer = polygon.Ellipses[0u];
        inoutEllipses.OuterKind = polygon.EllipseKinds[0u];
    }
    else
    {
#line 288 "projected_solid_angle.lusl"
        if (polygon.EllipseKinds[i] == PROJECTED_ELLIPSE_INNER)
        {
            inoutEllipses.Inner = polygon.Ellipses[i];
        }
        else
        {
            inoutEllipses.Outer = polygon.Ellipses[i];
            inoutEllipses.OuterKind = polygon.EllipseKinds[i];
        }
    }
}
float2 SampleSectorBetweenEllipses(float2 randomNumbers, float targetArea, float2 innerEllipse, float2 outerEllipse, float2 direction0, float2 direction1, uint iterationCount)
{
#line 308 "projected_solid_angle.lusl"
    float2 quadDirection0 = normalize(direction0);
    float2 quadDirection2 = normalize(direction1);
    float2 quadDirection1 = quadDirection0 + quadDirection2;
    float innerFactor0 = GetEllipseNormalizedDirectionFactor(innerEllipse, quadDirection0);
    float innerFactor1 = GetEllipseDirectionFactor(innerEllipse, quadDirection1);
    float innerFactor2 = GetEllipseNormalizedDirectionFactor(innerEllipse, quadDirection2);
    float outerFactor0 = GetEllipseNormalizedDirectionFactor(outerEllipse, quadDirection0);
    float outerFactor1 = GetEllipseDirectionFactor(outerEllipse, quadDirection1);
    float outerFactor2 = GetEllipseNormalizedDirectionFactor(outerEllipse, quadDirection2);
    float quadArea0 = (outerFactor0 * outerFactor1) - (innerFactor0 * innerFactor1);
    float quadArea1 = (outerFactor1 * outerFactor2) - (innerFactor1 * innerFactor2);
#line 320 "projected_solid_angle.lusl"
    float targetQuadArea = MixWithMultiplyAdd(-quadArea0, quadArea1, randomNumbers.x);
    bool isFirstQuad = targetQuadArea <= 0.0f;
    quadDirection2 = (isFirstQuad == true) ? quadDirection0 : quadDirection2;
    innerFactor2 = (isFirstQuad == true) ? innerFactor0 : innerFactor2;
    outerFactor2 = (isFirstQuad == true) ? outerFactor0 : outerFactor2;
    targetQuadArea += (isFirstQuad == true) ? quadArea0 : (-quadArea1);
    targetQuadArea *= abs(ComputeDeterminant(quadDirection1, quadDirection2));
#line 328 "projected_solid_angle.lusl"
    float2 innerNormal = (quadDirection1 * innerFactor1) + (quadDirection2 * innerFactor2);
    float2 outerNormal = (quadDirection1 * outerFactor1) + (quadDirection2 * outerFactor2);
    innerNormal = TransformByEllipse(innerEllipse, innerNormal);
    outerNormal = TransformByEllipse(outerEllipse, outerNormal);
    float innerOffset = dot(innerNormal, quadDirection1) * innerFactor1;
    float outerOffset = dot(outerNormal, quadDirection1) * outerFactor1;
    float4 quadratic = MakeOuterProduct(Rotate90(quadDirection2) * (outerOffset * outerFactor2), innerNormal) - MakeOuterProduct((Rotate90(quadDirection2) * (innerOffset * innerFactor2)) + (innerNormal * targetQuadArea), outerNormal);
#line 338 "projected_solid_angle.lusl"
    float2 currentDirection = SolveHomogeneousQuadratic(quadratic);
#line 341 "projected_solid_angle.lusl"
    iterationCount = (abs(randomNumbers.x - 0.5f) <= (0.5f - PROJECTED_POLYGON_ITERATION_BOUNDARY_TOLERANCE)) ? iterationCount : 0u;
#line 343 "projected_solid_angle.lusl"
    float innerReciprocalSquareRootDeterminant = GetEllipseReciprocalSquareRootDeterminant(innerEllipse);
    float outerReciprocalSquareRootDeterminant = GetEllipseReciprocalSquareRootDeterminant(outerEllipse);
    [loop]
    for (uint i = 0u; i != iterationCount; i++)
    {
#line 347 "projected_solid_angle.lusl"
        currentDirection = NormalizeApproximatelyAndFlip(currentDirection, quadDirection1);
        float2 innerDirection = TransformByEllipse(innerEllipse, currentDirection);
        float2 outerDirection = TransformByEllipse(outerEllipse, currentDirection);
#line 351 "projected_solid_angle.lusl"
        float directionDeterminant = max(0.0f, dot(currentDirection, Rotate90(quadDirection0)));
        float error = targetArea - ComputeAreaBetweenEllipsesFromAngles(innerReciprocalSquareRootDeterminant, ComputeSectorAngle(directionDeterminant, innerReciprocalSquareRootDeterminant * dot(quadDirection0, innerDirection)), outerReciprocalSquareRootDeterminant, ComputeSectorAngle(directionDeterminant, outerReciprocalSquareRootDeterminant * dot(quadDirection0, outerDirection)));
#line 362 "projected_solid_angle.lusl"
        quadratic = MakeOuterProduct(innerDirection - outerDirection, Rotate90(currentDirection)) - MakeOuterProduct(innerDirection * (2.0f * error), outerDirection);
#line 364 "projected_solid_angle.lusl"
        currentDirection = SolveHomogeneousQuadratic(quadratic);
    }
#line 367 "projected_solid_angle.lusl"
    currentDirection = (dot(currentDirection, quadDirection1) >= 0.0f) ? currentDirection : (-currentDirection);
    float innerFactor = 1.0f / GetEllipseDirectionFactorReciprocalSquare(innerEllipse, currentDirection);
    float outerFactor = 1.0f / GetEllipseDirectionFactorReciprocalSquare(outerEllipse, currentDirection);
    return currentDirection * sqrt(MixWithMultiplyAdd(innerFactor, outerFactor, randomNumbers.y));
}
#line 373 "projected_solid_angle.lusl"
uint ClipPolygonToUpperHemisphere(float3 positions[7], uint vertexCount, out float3 outPositions[8])
{
#line 377 "projected_solid_angle.lusl"
    outPositions = LudusProjectedSolidAngleZero0();
    uint outCount = 0u;
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_INPUT_VERTICES; i++)
    {
#line 381 "projected_solid_angle.lusl"
        if (i >= vertexCount)
        {
            break;
        }
        float3 start = positions[i];
        float3 end = positions[((i + 1u) < vertexCount) ? (i + 1u) : 0u];
        if (start.z >= 0.0f)
        {
            outPositions[outCount] = start;
            outCount++;
        }
        if (((start.z > 0.0f) && (end.z < 0.0f)) || ((start.z < 0.0f) && (end.z > 0.0f)))
        {
            float t = start.z / (start.z - end.z);
            outPositions[outCount] = float3(MixWithMultiplyAdd(start.x, end.x, t), MixWithMultiplyAdd(start.y, end.y, t), 0.0f);
#line 397 "projected_solid_angle.lusl"
            outCount++;
        }
    }
    return (outCount >= 3u) ? outCount : 0u;
}
#line 403 "projected_solid_angle.lusl"
bool TryClipProjectedPolygonToUpperHemisphere(ProjectedPolygonInput polygon, inout ProjectedPolygonInput inoutPolygon)
{
#line 406 "projected_solid_angle.lusl"
    uint MINIMUM_VERTEX_COUNT = 3u;
    if ((polygon.VertexCount < MINIMUM_VERTEX_COUNT) || (polygon.VertexCount > MAX_PROJECTED_POLYGON_INPUT_VERTICES))
    {
        return false;
    }
    for (uint i = 0u; i < polygon.VertexCount; i++)
    {
        if (IsFiniteBits(polygon.PositionsTangent[i]) == false)
        {
            return false;
        }
    }
    float maximumMagnitude = 0.0f;
    for (uint i = 0u; i < polygon.VertexCount; i++)
    {
        float3 value = abs(polygon.PositionsTangent[i]);
        maximumMagnitude = max(maximumMagnitude, max(value.x, max(value.y, value.z)));
    }
    if (maximumMagnitude == 0.0f)
    {
        inoutPolygon = LudusProjectedSolidAngleZero2();
        return true;
    }
    float3 positions[7];
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_INPUT_VERTICES; i++)
    {
        positions[i] = (i < polygon.VertexCount) ? (polygon.PositionsTangent[i] / maximumMagnitude) : float3(0.0f);
    }
    float3 clipped[8];
    uint count = ClipPolygonToUpperHemisphere(positions, polygon.VertexCount, clipped);
    if (count > MAX_PROJECTED_POLYGON_INPUT_VERTICES)
    {
        return false;
    }
    ProjectedPolygonInput result = LudusProjectedSolidAngleZero2();
    result.VertexCount = count;
    for (uint i = 0u; i < count; i++)
    {
        result.PositionsTangent[i] = clipped[i];
    }
    inoutPolygon = result;
    return true;
}
#line 455 "projected_solid_angle.lusl"
float3 NormalizeProjectedDirection(float3 directionTangent)
{
    float magnitude = max(abs(directionTangent.x), max(abs(directionTangent.y), abs(directionTangent.z)));
    return (magnitude > 0.0f) ? NormalizeOrZero(directionTangent / magnitude) : float3(0.0f);
}
float ComputeProjectedSolidAngleEdge(float3 startTangent, float3 endTangent)
{
    float3 edgeNormalTangent = ComputeStableCross(startTangent, endTangent);
    float sine = length(edgeNormalTangent);
    if (sine == 0.0f)
    {
        return 0.0f;
    }
#line 469 "projected_solid_angle.lusl"
    return edgeNormalTangent.z * (ComputeSectorAngle(sine, dot(startTangent, endTangent)) / sine);
}
#line 481 "projected_solid_angle.lusl"
float ComputeRasterProjectedSolidAngleEdge(float3 startTangent, float3 endTangent)
{
    float EDGE_RATIO_COEFFICIENT_0 = 1.570796307f;
    float EDGE_RATIO_COEFFICIENT_1 = -0.9999960003f;
    float EDGE_RATIO_COEFFICIENT_2 = 0.785263024f;
    float EDGE_RATIO_COEFFICIENT_3 = -0.664857777f;
    float EDGE_RATIO_COEFFICIENT_4 = 0.57641359f;
    float EDGE_RATIO_COEFFICIENT_5 = -0.480613399f;
    float EDGE_RATIO_COEFFICIENT_6 = 0.3483872593f;
    float EDGE_RATIO_COEFFICIENT_7 = -0.1921039182f;
    float EDGE_RATIO_COEFFICIENT_8 = 0.06787372794f;
    float EDGE_RATIO_COEFFICIENT_9 = -0.01116282393f;
    float3 edgeNormalTangent = ComputeStableCross(startTangent, endTangent);
    float cosine = clamp(dot(startTangent, endTangent), (-1.0f), 1.0f);
    bool isObtuse = cosine < 0.0f;
    cosine = abs(cosine);
    float ratio = EDGE_RATIO_COEFFICIENT_9;
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_8);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_7);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_6);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_5);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_4);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_3);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_2);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_1);
    ratio = fma(ratio, cosine, EDGE_RATIO_COEFFICIENT_0);
    if (isObtuse == true)
    {
        float sine = length(edgeNormalTangent);
        if (sine == 0.0f)
        {
            return 0.0f;
        }
        return edgeNormalTangent.z * ((PI / sine) - ratio);
    }
    return edgeNormalTangent.z * ratio;
}
#line 519 "projected_solid_angle.lusl"
float ComputeProjectedSolidAngleIntegral(ProjectedPolygonInput polygon)
{
    uint MINIMUM_VERTEX_COUNT = 3u;
    if ((polygon.VertexCount < MINIMUM_VERTEX_COUNT) || (polygon.VertexCount > MAX_PROJECTED_POLYGON_INPUT_VERTICES))
    {
        return 0.0f;
    }
    float3 aTangent = NormalizeProjectedDirection(polygon.PositionsTangent[0u]);
    float3 bTangent = NormalizeProjectedDirection(polygon.PositionsTangent[1u]);
    float3 cTangent = NormalizeProjectedDirection(polygon.PositionsTangent[2u]);
    if (dot(aTangent, ComputeStableCross(bTangent, cTangent)) == 0.0f)
    {
        return 0.0f;
    }
    float3 firstTangent = float3(0.0f);
    float3 previousTangent = float3(0.0f);
    uint count = 0u;
    float integral = 0.0f;
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_INPUT_VERTICES; i++)
    {
#line 539 "projected_solid_angle.lusl"
        if (i >= polygon.VertexCount)
        {
            break;
        }
        float3 startTangent = polygon.PositionsTangent[i];
        float3 endTangent = polygon.PositionsTangent[0u];
        if ((i + 1u) < polygon.VertexCount)
        {
            endTangent = polygon.PositionsTangent[(i + 1u) % MAX_PROJECTED_POLYGON_INPUT_VERTICES];
        }
        if (IsFiniteBits(startTangent) == false)
        {
            return 0.0f;
        }
#line 554 "projected_solid_angle.lusl"
        startTangent = NormalizeProjectedDirection(startTangent);
        endTangent = NormalizeProjectedDirection(endTangent);
        if (startTangent.z >= 0.0f)
        {
            integral += ComputeProjectedSolidAngleEdge(previousTangent, startTangent);
            if (count == 0u)
            {
                firstTangent = startTangent;
            }
            previousTangent = startTangent;
            count++;
        }
        if (((startTangent.z > 0.0f) && (endTangent.z < 0.0f)) || ((startTangent.z < 0.0f) && (endTangent.z > 0.0f)))
        {
            float t = startTangent.z / (startTangent.z - endTangent.z);
            float3 intersectionTangent = NormalizeOrZero(float3(lerp(startTangent.xy, endTangent.xy, t), 0.0f));
            integral += ComputeProjectedSolidAngleEdge(previousTangent, intersectionTangent);
            if (count == 0u)
            {
                firstTangent = intersectionTangent;
            }
            previousTangent = intersectionTangent;
            count++;
        }
    }
    integral += ComputeProjectedSolidAngleEdge(previousTangent, firstTangent);
    return (count >= MINIMUM_VERTEX_COUNT) ? min(abs(integral) * 0.5f, PI) : 0.0f;
}
#line 583 "projected_solid_angle.lusl"
float ComputeProjectedTriangleIntegral(float3 aTangent, float3 bTangent, float3 cTangent)
{
    if (((IsFiniteBits(aTangent) == false) || (IsFiniteBits(bTangent) == false)) || (IsFiniteBits(cTangent) == false))
    {
        return 0.0f;
    }
    if (((aTangent.z >= 0.0f) && (bTangent.z >= 0.0f)) && (cTangent.z >= 0.0f))
    {
        aTangent = NormalizeProjectedDirection(aTangent);
        bTangent = NormalizeProjectedDirection(bTangent);
        cTangent = NormalizeProjectedDirection(cTangent);
        if (dot(aTangent, ComputeStableCross(bTangent, cTangent)) == 0.0f)
        {
            return 0.0f;
        }
        float integral = (ComputeProjectedSolidAngleEdge(aTangent, bTangent) + ComputeProjectedSolidAngleEdge(bTangent, cTangent)) + ComputeProjectedSolidAngleEdge(cTangent, aTangent);
#line 601 "projected_solid_angle.lusl"
        return min(abs(integral) * 0.5f, PI);
    }
    ProjectedPolygonInput polygon = LudusProjectedSolidAngleZero2();
    uint TRIANGLE_CORNER_COUNT = 3u;
    polygon.VertexCount = TRIANGLE_CORNER_COUNT;
    polygon.PositionsTangent[0u] = aTangent;
    polygon.PositionsTangent[1u] = bTangent;
    polygon.PositionsTangent[2u] = cTangent;
    return ComputeProjectedSolidAngleIntegral(polygon);
}
ProjectedSolidAnglePolygon MakeEmptyProjectedSolidAnglePolygon(bool isMirrored)
{
    ProjectedSolidAnglePolygon result;
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_VERTICES; i++)
    {
#line 616 "projected_solid_angle.lusl"
        result.VerticesXy[i] = float2(0.0f);
        result.Ellipses[i] = float2(0.0f);
        result.EllipseKinds[i] = PROJECTED_ELLIPSE_OUTER;
        result.SectorProjectedSolidAngles[i] = 0.0f;
    }
    result.InnerEllipse0 = float2(0.0f);
    result.IsCentralCase = true;
    result.ProjectedSolidAngle = 0.0f;
    result.VertexCount = 0u;
    result.IsMirrored = isMirrored;
    return result;
}
#line 630 "projected_solid_angle.lusl"
bool TryPrepareProjectedSolidAnglePolygon(ProjectedPolygonInput polygon, out ProjectedSolidAnglePolygon outPolygon)
{
    outPolygon = MakeEmptyProjectedSolidAnglePolygon(false);
    if ((polygon.VertexCount < 3u) || (polygon.VertexCount > MAX_PROJECTED_POLYGON_INPUT_VERTICES))
    {
        return false;
    }
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_INPUT_VERTICES; i++)
    {
#line 639 "projected_solid_angle.lusl"
        if ((i < polygon.VertexCount) && (IsFiniteBits(polygon.PositionsTangent[i]) == false))
        {
            return false;
        }
    }
    float orientation = dot(polygon.PositionsTangent[0u], ComputeStableCross(polygon.PositionsTangent[1u], polygon.PositionsTangent[2u]));
#line 646 "projected_solid_angle.lusl"
    if (((orientation > 0.0f) || (orientation < 0.0f)) == false)
    {
        return true;
    }
    bool isMirrored = orientation < 0.0f;
    float3 positions[7];
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_INPUT_VERTICES; i++)
    {
#line 654 "projected_solid_angle.lusl"
        positions[i] = polygon.PositionsTangent[i];
        positions[i].y = (isMirrored == true) ? (-positions[i].y) : positions[i].y;
    }
    float3 clipped[8];
    uint count = ClipPolygonToUpperHemisphere(positions, polygon.VertexCount, clipped);
    ProjectedSolidAnglePolygon result = MakeEmptyProjectedSolidAnglePolygon(isMirrored);
    if (count == 0u)
    {
        outPolygon = result;
        return true;
    }
#line 667 "projected_solid_angle.lusl"
    result.VertexCount = count;
    float2 ellipses[8];
    uint kinds[8];
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_VERTICES; i++)
    {
#line 672 "projected_solid_angle.lusl"
        ellipses[i] = float2(0.0f);
        kinds[i] = PROJECTED_ELLIPSE_OUTER;
        if (i < count)
        {
            result.VerticesXy[i] = clipped[i].xy;
            ellipses[i] = MakeEllipseFromEdge(clipped[i], clipped[((i + 1u) < count) ? (i + 1u) : 0u], kinds[i]);
        }
    }
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_VERTICES; i++)
    {
#line 682 "projected_solid_angle.lusl"
        if (i >= count)
        {
            break;
        }
        uint previous = (i > 0u) ? (i - 1u) : (count - 1u);
        bool isInner = kinds[i] == PROJECTED_ELLIPSE_INNER;
        result.Ellipses[i] = (isInner == true) ? ellipses[previous] : ellipses[i];
        result.EllipseKinds[i] = (isInner == true) ? kinds[previous] : kinds[i];
        if ((kinds[previous] == PROJECTED_ELLIPSE_INNER) && (isInner == false))
        {
            result.InnerEllipse0 = ellipses[previous];
            result.IsCentralCase = false;
        }
    }
#line 697 "projected_solid_angle.lusl"
    if (result.IsCentralCase == true)
    {
#line 700 "projected_solid_angle.lusl"
        [unroll]
        for (uint i = 0u; i < MAX_PROJECTED_POLYGON_VERTICES; i++)
        {
#line 702 "projected_solid_angle.lusl"
            if (i >= count)
            {
                break;
            }
            result.SectorProjectedSolidAngles[i] = (result.EllipseKinds[i] == PROJECTED_ELLIPSE_DEGENERATE) ? 0.0f : ComputeEllipseAreaInSector(result.Ellipses[i], result.VerticesXy[i], result.VerticesXy[((i + 1u) < count) ? (i + 1u) : 0u]);
#line 712 "projected_solid_angle.lusl"
            result.ProjectedSolidAngle += result.SectorProjectedSolidAngles[i];
        }
    }
    else
    {
#line 718 "projected_solid_angle.lusl"
        SortConvexPolygonVertices(result);
        SectorEllipses sector;
        sector.Inner = float2(0.0f);
        sector.Outer = float2(0.0f);
        sector.OuterKind = PROJECTED_ELLIPSE_OUTER;
        [unroll]
        for (uint i = 0u; (i + 1u) < MAX_PROJECTED_POLYGON_VERTICES; i++)
        {
#line 725 "projected_solid_angle.lusl"
            if ((i + 1u) >= count)
            {
                break;
            }
            AdvanceSectorEllipses(result, i, sector);
            result.SectorProjectedSolidAngles[i] = (sector.OuterKind == PROJECTED_ELLIPSE_DEGENERATE) ? 0.0f : ComputeAreaBetweenEllipsesInSector(sector.Inner, sector.Outer, result.VerticesXy[i], result.VerticesXy[i + 1u]);
#line 736 "projected_solid_angle.lusl"
            result.ProjectedSolidAngle += result.SectorProjectedSolidAngles[i];
        }
    }
    outPolygon = result;
    return true;
}
#line 744 "projected_solid_angle.lusl"
bool TrySampleProjectedSolidAnglePolygon(ProjectedSolidAnglePolygon polygon, float2 randomNumbers, out float3 outDirectionTangent)
{
#line 748 "projected_solid_angle.lusl"
    outDirectionTangent = float3(0.0f);
    uint count = polygon.VertexCount;
    if ((((((all(randomNumbers >= float2(0.0f)) == true) && (all(randomNumbers <= float2(1.0f)) == true)) == false) || ((polygon.ProjectedSolidAngle > 0.0f) == false)) || (count < 3u)) || (count > MAX_PROJECTED_POLYGON_VERTICES))
    {
#line 753 "projected_solid_angle.lusl"
        return false;
    }
#line 756 "projected_solid_angle.lusl"
    float remaining = randomNumbers.x * polygon.ProjectedSolidAngle;
    uint sectorCount = (polygon.IsCentralCase == true) ? count : (count - 1u);
    uint selected = MAX_PROJECTED_POLYGON_VERTICES;
    float selectedTarget = 0.0f;
    SectorEllipses ellipses;
    ellipses.Inner = float2(0.0f);
    ellipses.Outer = float2(0.0f);
    ellipses.OuterKind = PROJECTED_ELLIPSE_OUTER;
    SectorEllipses selectedEllipses = ellipses;
    [unroll]
    for (uint i = 0u; i < MAX_PROJECTED_POLYGON_VERTICES; i++)
    {
#line 767 "projected_solid_angle.lusl"
        if (i >= sectorCount)
        {
            break;
        }
        float area = polygon.SectorProjectedSolidAngles[i];
        if (polygon.IsCentralCase == false)
        {
            AdvanceSectorEllipses(polygon, i, ellipses);
        }
        if (area > 0.0f)
        {
            selected = i;
            selectedTarget = remaining;
            selectedEllipses = ellipses;
        }
        if (remaining < area)
        {
            break;
        }
        remaining -= area;
    }
    if (selected == MAX_PROJECTED_POLYGON_VERTICES)
    {
        return false;
    }
    float sectorArea = polygon.SectorProjectedSolidAngles[selected];
    selectedTarget = min(selectedTarget, sectorArea);
    float2 direction0 = polygon.VerticesXy[selected];
    float2 sampled;
    if (polygon.IsCentralCase == true)
    {
#line 799 "projected_solid_angle.lusl"
        float2 outerEllipse = polygon.Ellipses[selected];
        float squareRootDeterminant = sqrt(GetEllipseDeterminant(outerEllipse));
        float angle = (2.0f * selectedTarget) * squareRootDeterminant;
        sampled = (direction0 * (cos(angle) * squareRootDeterminant)) + (Rotate90(TransformByEllipse(outerEllipse, direction0)) * sin(angle));
#line 804 "projected_solid_angle.lusl"
        sampled = sampled * sqrt(randomNumbers.y / GetEllipseDirectionFactorReciprocalSquare(outerEllipse, sampled));
    }
    else
    {
#line 809 "projected_solid_angle.lusl"
        sampled = SampleSectorBetweenEllipses(float2(selectedTarget / sectorArea, randomNumbers.y), selectedTarget, selectedEllipses.Inner, selectedEllipses.Outer, direction0, polygon.VerticesXy[selected + 1u], PROJECTED_POLYGON_ITERATION_COUNT);
    }
#line 818 "projected_solid_angle.lusl"
    float z = sqrt(max(0.0f, fma(-sampled.x, sampled.x, fma(-sampled.y, sampled.y, 1.0f))));
    float3 direction = float3(sampled.x, (polygon.IsMirrored == true) ? (-sampled.y) : sampled.y, z);
    if (IsFiniteBits(direction) == false)
    {
        return false;
    }
    outDirectionTangent = direction;
    return true;
}
#line 829 "projected_solid_angle.lusl"
float EvaluateProjectedSolidAnglePolygonDensity(ProjectedSolidAnglePolygon polygon, float3 directionTangent)
{
    if (((IsFiniteBits(directionTangent) == false) || ((polygon.ProjectedSolidAngle > 0.0f) == false)) || (directionTangent.z <= 0.0f))
    {
#line 834 "projected_solid_angle.lusl"
        return 0.0f;
    }
    return directionTangent.z / polygon.ProjectedSolidAngle;
}
// clang-format on
