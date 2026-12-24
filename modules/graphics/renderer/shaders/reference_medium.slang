// Generated from reference_medium.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU twin of reference_medium.cpp: the RT1 reference kernel's bounded homogeneous absorbing and single-scattering
// medium. Every function repeats the CPU oracle's float32 arithmetic in the same order; see
// ReferenceMediumDescription.
// Thanks to Julian Fong, Magnus Wrenninge, Christopher Kulla and Ralf Habel, "Production Volume Rendering",
// SIGGRAPH 2017 course, https://doi.org/10.1145/3084873.3084907, sections 2.3.1, 3.2 and 3.4, for closed-form
// homogeneous transmittance accumulated over ordered boundary crossings, and to Sven Woop, Carsten Benthin and
// Ingo Wald, "Watertight Ray/Triangle Intersection", JCGT 2(1), 2013, section 3,
// https://jcgt.org/published/0002/01/05/paper.pdf, for the sheared edge test, here with a top-left-style tie
// rule for exactly zero edge functions.
//
// The including kernel supplies SceneValue, the Parameters Tile word and ComputeBvhEdgeFunction
// (ray_bvh_traversal.slang).
// The phase model of the medium's scattering events: the second header word's w (ReferenceMediumData::Phase).
// IsReferenceMediumScattering in reference_medium.h: any channel of the scattering coefficient is positive.
// A zero edge function admits the hit for one direction class of its edge, so exactly one of the two triangles
// sharing the edge, which traverse it in opposite directions, keeps it.
// Attenuate the unit-direction segment [0, lengthWorld] from originWorld. inoutInside is the inside count (0 or 1)
// at the origin; shouldDeriveStart replaces it with the count implied by every crossing along the ray. Returns
// false, keeping both outputs, when a count leaves {0, 1}.
// FindReferenceMediumSpan in reference_medium.cpp: the span of the segment [0, lengthWorld] over which single
// scattering draws its event, from the first crossing (or the origin when it is inside) to the last crossing (or the
// segment end when that is inside), and the inside count at the origin. Returns false, keeping the outputs, when a
// count leaves {0, 1}.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_polarization.slang"
void LudusReferenceMediumWrap0(inout int target, int value)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) + asuint(value));
        return;
    default:
        target = target + value;
        return;
    }
}
int LudusReferenceMediumWrap1(int a)
{
    __target_switch
    {
    case metal:
        return asint(0u - asuint(a));
    default:
        return -a;
    }
}
int LudusReferenceMediumWrap2(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
#line 1 "reference_medium.lusl"
static const uint MEDIUM_TRIANGLE_CORNERS = 3u;
#line 32 "reference_medium.lusl"
bool HasMedium()
{
    return Tile.z != 0u;
}
float3 GetMediumAbsorptionPerWorld()
{
    return SceneValue(Tile.y).xyz;
}
float3 GetMediumScatteringPerWorld()
{
    return SceneValue(Tile.y + 1u).xyz;
}
#line 45 "reference_medium.lusl"
WavePhaseModel GetMediumPhaseModel()
{
    return WavePhaseModel(uint(SceneValue(Tile.y + 1u).w));
}
#line 50 "reference_medium.lusl"
bool IsMediumScattering()
{
    float3 scattering = GetMediumScatteringPerWorld();
    return (HasMedium() == true) && (((scattering.x > 0.0f) || (scattering.y > 0.0f)) || (scattering.z > 0.0f));
}
float3 GetMediumCornerWorld(uint triangle, uint corner)
{
    return SceneValue(((Tile.y + 2u) + (triangle * 3u)) + corner).xyz;
}
#line 63 "reference_medium.lusl"
bool IsZeroMediumEdgeAdmitted(float2 from, float2 to, bool isPositiveWinding)
{
    bool isAscending = (from.x < to.x) || ((from.x == to.x) && (from.y < to.y));
    return isAscending == isPositiveWinding;
}
bool IntersectMediumTriangle(float3 cornersWorld[3], float3 originWorld, float3 directionWorld, out float outDistanceWorld)
{
#line 73 "reference_medium.lusl"
    outDistanceWorld = 0.0f;
    uint z = 0u;
    for (uint axis = 1u; axis < 3u; axis++)
    {
        if (abs(directionWorld[axis]) > abs(directionWorld[z]))
        {
#line 78 "reference_medium.lusl"
            z = axis;
        }
    }
#line 80 "reference_medium.lusl"
    uint x = (z + 1u) % 3u;
    uint y = (x + 1u) % 3u;
    if (directionWorld[z] < 0.0f)
    {
        uint swapped = x;
        x = y;
        y = swapped;
    }
    float shearX = directionWorld[x] / directionWorld[z];
    float shearY = directionWorld[y] / directionWorld[z];
    float shearZ = 1.0f / directionWorld[z];
    float2 sheared[3];
    float3 depth;
    for (uint corner = 0u; corner < 3u; corner++)
    {
        float dz = cornersWorld[corner][z] - originWorld[z];
        sheared[corner] = float2((cornersWorld[corner][x] - originWorld[x]) - (shearX * dz), (cornersWorld[corner][y] - originWorld[y]) - (shearY * dz));
#line 98 "reference_medium.lusl"
        depth[corner] = dz * shearZ;
    }
#line 101 "reference_medium.lusl"
    float3 edge = float3(ComputeBvhEdgeFunction(sheared[2u], sheared[1u]), ComputeBvhEdgeFunction(sheared[0u], sheared[2u]), ComputeBvhEdgeFunction(sheared[1u], sheared[0u]));
#line 104 "reference_medium.lusl"
    if ((any(edge < float3(0.0f)) == true) && (any(edge > float3(0.0f)) == true))
    {
#line 105 "reference_medium.lusl"
        return false;
    }
#line 106 "reference_medium.lusl"
    float determinant = (edge.x + edge.y) + edge.z;
    if (determinant == 0.0f)
    {
#line 108 "reference_medium.lusl"
        return false;
    }
#line 109 "reference_medium.lusl"
    for (uint i = 0u; i < 3u; i++)
    {
        if ((edge[i] == 0.0f) && (IsZeroMediumEdgeAdmitted(sheared[(i + 1u) % 3u], sheared[(i + 2u) % 3u], determinant > 0.0f) == false))
        {
            return false;
        }
    }
#line 115 "reference_medium.lusl"
    float hitDistanceWorld = (((edge.x * depth.x) + (edge.y * depth.y)) + (edge.z * depth.z)) / determinant;
    if ((IsFiniteBits(hitDistanceWorld) == false) || (hitDistanceWorld <= 0.0f))
    {
#line 117 "reference_medium.lusl"
        return false;
    }
#line 118 "reference_medium.lusl"
    outDistanceWorld = hitDistanceWorld;
    return true;
}
#line 124 "reference_medium.lusl"
bool AttenuateMediumSegment(float3 originWorld, float3 directionWorld, float lengthWorld, bool shouldDeriveStart, inout uint inoutInside, out float3 outTransmittance)
{
#line 131 "reference_medium.lusl"
    outTransmittance = float3(1.0f);
    if (HasMedium() == false)
    {
#line 133 "reference_medium.lusl"
        return true;
    }
    int totalSign = 0;
    int segmentSign = 0;
    float signedDistance = 0.0f;
    for (uint triangle = 0u; triangle < Tile.z; triangle++)
    {
        float3 cornersWorld[3];
        for (uint corner = 0u; corner < 3u; corner++)
        {
#line 142 "reference_medium.lusl"
            cornersWorld[corner] = GetMediumCornerWorld(triangle, corner);
        }
#line 143 "reference_medium.lusl"
        float distanceWorld;
        if (IntersectMediumTriangle(cornersWorld, originWorld, directionWorld, distanceWorld) == false)
        {
#line 145 "reference_medium.lusl"
            continue;
        }
#line 146 "reference_medium.lusl"
        float facing = dot(cross(cornersWorld[1u] - cornersWorld[0u], cornersWorld[2u] - cornersWorld[0u]), directionWorld);
        if (facing == 0.0f)
        {
#line 148 "reference_medium.lusl"
            continue;
        }
        int sign = (facing < 0.0f) ? 1 : (-1);
        LudusReferenceMediumWrap0(totalSign, sign);
        if (distanceWorld < lengthWorld)
        {
            LudusReferenceMediumWrap0(segmentSign, sign);
            signedDistance += float(sign) * distanceWorld;
        }
    }
    int start = (shouldDeriveStart == true) ? LudusReferenceMediumWrap1(totalSign) : int(inoutInside);
    int end = LudusReferenceMediumWrap2(start, segmentSign);
    if ((((start < 0) || (start > 1)) || (end < 0)) || (end > 1))
    {
#line 161 "reference_medium.lusl"
        return false;
    }
#line 162 "reference_medium.lusl"
    float insideWorld = max(0.0f, (float(end) * lengthWorld) - signedDistance);
#line 164 "reference_medium.lusl"
    float3 extinctionPerWorld = GetMediumAbsorptionPerWorld() + GetMediumScatteringPerWorld();
    outTransmittance = exp(-(extinctionPerWorld * insideWorld));
    inoutInside = uint(end);
    return true;
}
#line 173 "reference_medium.lusl"
bool FindMediumSpan(float3 originWorld, float3 directionWorld, float lengthWorld, bool shouldDeriveStart, uint startInside, inout float inoutSpanStartWorld, inout float inoutSpanEndWorld, inout uint inoutSpanStartInside)
{
#line 182 "reference_medium.lusl"
    int totalSign = 0;
    int segmentSign = 0;
    float firstWorld = lengthWorld;
    float lastWorld = 0.0f;
    for (uint triangle = 0u; triangle < Tile.z; triangle++)
    {
        float3 cornersWorld[3];
        for (uint corner = 0u; corner < 3u; corner++)
        {
#line 190 "reference_medium.lusl"
            cornersWorld[corner] = GetMediumCornerWorld(triangle, corner);
        }
#line 191 "reference_medium.lusl"
        float distanceWorld;
        if (IntersectMediumTriangle(cornersWorld, originWorld, directionWorld, distanceWorld) == false)
        {
#line 193 "reference_medium.lusl"
            continue;
        }
#line 194 "reference_medium.lusl"
        float facing = dot(cross(cornersWorld[1u] - cornersWorld[0u], cornersWorld[2u] - cornersWorld[0u]), directionWorld);
        if (facing == 0.0f)
        {
#line 196 "reference_medium.lusl"
            continue;
        }
#line 197 "reference_medium.lusl"
        int sign = (facing < 0.0f) ? 1 : (-1);
        LudusReferenceMediumWrap0(totalSign, sign);
        if (distanceWorld < lengthWorld)
        {
            LudusReferenceMediumWrap0(segmentSign, sign);
            firstWorld = min(firstWorld, distanceWorld);
            lastWorld = max(lastWorld, distanceWorld);
        }
    }
    int start = (shouldDeriveStart == true) ? LudusReferenceMediumWrap1(totalSign) : int(startInside);
    int end = LudusReferenceMediumWrap2(start, segmentSign);
    if ((((start < 0) || (start > 1)) || (end < 0)) || (end > 1))
    {
#line 209 "reference_medium.lusl"
        return false;
    }
#line 210 "reference_medium.lusl"
    inoutSpanStartInside = uint(start);
    inoutSpanStartWorld = (start == 1) ? 0.0f : firstWorld;
    inoutSpanEndWorld = (end == 1) ? lengthWorld : lastWorld;
    if (inoutSpanEndWorld < inoutSpanStartWorld)
    {
#line 214 "reference_medium.lusl"
        inoutSpanEndWorld = inoutSpanStartWorld;
    }
#line 215 "reference_medium.lusl"
    return true;
}
// clang-format on
