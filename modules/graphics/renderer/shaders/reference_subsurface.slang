// Generated from reference_subsurface.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU twin of reference_subsurface.cpp: subsurface scattering of positive-distance Skin materials in the RT1 reference
// kernels. Every function repeats the CPU oracle's binary32 operations in the same order (the oracle evaluates exp and
// log in binary64 and rounds); renderer-systems.md, "Reference skin subsurface scattering", declares the integral.
// Thanks to Per H. Christensen and Brent Burley, "Approximate Reflectance Profiles for Efficient Subsurface
// Scattering", Pixar Technical Memo 15-04 (2015), https://www.seanet.com/~myandper/abstract/memo1504.htm, sections
// 2-4, for the normalized diffusion profile; to Alan King, Christopher Kulla, Alejandro Conty and Marcos Fajardo,
// "BSSRDF Importance Sampling", SIGGRAPH 2013 Talks, article 48, https://doi.org/10.1145/2504459.2504520, for probing
// along three axes combined by multiple importance sampling; and to Matt Pharr, Wenzel Jakob and Greg Humphreys,
// "Physically Based Rendering", 3rd edition, section 15.4,
// https://pbr-book.org/3ed-2018/Light_Transport_II_Volume_Rendering/Sampling_Subsurface_Reflection_Functions, for the
// probe chord and its area density. reference_subsurface.cpp records Ludus's departures.
//
// The including kernel supplies SceneValue, the Parameters fields BoundsMinimumWorld (w: one-based subsurface block
// start), Options (z: instance count bits), Offsets and Counts, and the walk of ray_bvh_traversal.slang.
// Ratio of the far component's decay length to the scattering distance, and the profile's 8 pi d r denominator.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
BvhHit LudusReferenceSubsurfaceZero0()
{
    BvhHit value;
    value.Triangle = 0u;
    value.DistanceWorld = 0.0f;
    value.Barycentric = float2(0.0f);
    value.HasExceededStack = false;
    return value;
}
#line 3 "reference_subsurface.lusl"
static const uint REFERENCE_SUBSURFACE_REFERENCE_STACK_SIZE = 64u;
#line 58 "reference_subsurface.lusl"
static const float SUBSURFACE_RADIUS_SCALE = 20.0f;
static const float SUBSURFACE_NEAR_WEIGHT = 0.25f;
static const float SUBSURFACE_NEAR_CAPTURED = 0.99999999793885f;
static const float SUBSURFACE_FAR_CAPTURED = 0.99872736620f;
static const float SUBSURFACE_NORMAL_AXIS_PROBABILITY = 0.5f;
static const float SUBSURFACE_TANGENT_AXIS_PROBABILITY = 0.25f;
#line 65 "reference_subsurface.lusl"
static const float SUBSURFACE_FAR_DISTANCE_SCALE = 3.0f;
static const float SUBSURFACE_PROFILE_DENOMINATOR_SCALE = 8.0f;
static const float SUBSURFACE_DIELECTRIC_REFLECTANCE = 0.04f;
static const float SUBSURFACE_BASIS_POLE_COSINE = 0.999f;
static const uint SUBSURFACE_AXES = 3u;
enum class SubsurfaceProbeMode : uint
{
    Count = 0u,
    Select = 1u,
    FindNearest = 2u,
};
#line 78 "reference_subsurface.lusl"
static const uint SUBSURFACE_EXIT = 0u;
static const uint SUBSURFACE_NULL = 1u;
static const uint SUBSURFACE_CAPACITY_EXCEEDED = 2u;
static const uint SUBSURFACE_INVALID = 3u;
#line 84 "reference_subsurface.lusl"
struct SubsurfaceExit
{
    uint Outcome;
    uint Triangle;
    float2 Barycentric;
    float3 PositionWorld;
    float3 Weight;
};
#line 93 "reference_subsurface.lusl"
uint GetSubsurfaceBlock()
{
    return asuint(BoundsMinimumWorld.w);
}
#line 98 "reference_subsurface.lusl"
float3 GetSubsurfaceDistanceWorld(uint instance)
{
    uint block = GetSubsurfaceBlock();
    return (block == 0u) ? float3(0.0f) : SceneValue((block - 1u) + instance).xyz;
}
uint GetSubsurfaceRegion(uint triangle)
{
    uint block = GetSubsurfaceBlock();
    if (block == 0u)
    {
#line 107 "reference_subsurface.lusl"
        return 4294967295u;
    }
#line 108 "reference_subsurface.lusl"
    uint word = ((block - 1u) + asuint(Options.z)) + (triangle / 4u);
    return asuint(SceneValue(word)[triangle % 4u]);
}
float GetSubsurfaceCapturedEnergy()
{
    return (SUBSURFACE_NEAR_WEIGHT * SUBSURFACE_NEAR_CAPTURED) + ((1.0f - SUBSURFACE_NEAR_WEIGHT) * SUBSURFACE_FAR_CAPTURED);
}
float EvaluateSubsurfaceChannelProfile(float distanceWorld, float radiusWorld)
{
    if (((distanceWorld <= 0.0f) || (radiusWorld <= 0.0f)) || (radiusWorld >= (SUBSURFACE_RADIUS_SCALE * distanceWorld)))
    {
#line 118 "reference_subsurface.lusl"
        return 0.0f;
    }
#line 119 "reference_subsurface.lusl"
    return (exp((-radiusWorld) / distanceWorld) + exp((-radiusWorld) / (SUBSURFACE_FAR_DISTANCE_SCALE * distanceWorld))) / ((((SUBSURFACE_PROFILE_DENOMINATOR_SCALE * PI) * distanceWorld) * radiusWorld) * GetSubsurfaceCapturedEnergy());
}
#line 123 "reference_subsurface.lusl"
float3 EvaluateSubsurfaceProfile(float3 distanceWorld, float radiusWorld)
{
    return float3(EvaluateSubsurfaceChannelProfile(distanceWorld.x, radiusWorld), EvaluateSubsurfaceChannelProfile(distanceWorld.y, radiusWorld), EvaluateSubsurfaceChannelProfile(distanceWorld.z, radiusWorld));
}
#line 130 "reference_subsurface.lusl"
struct SubsurfaceSlabFractions
{
    float Reflected;
    float Transmitted;
};
#line 136 "reference_subsurface.lusl"
SubsurfaceSlabFractions EvaluateSubsurfaceSlab(float albedo, float scaledThickness)
{
    float clampedAlbedo = clamp(albedo, 0.0f, 1.0f);
    float opticalDepth = scaledThickness * 8.0f;
#line 141 "reference_subsurface.lusl"
    float CONSERVATIVE_H = 2.90781f;
    float CONSERVATIVE_H_SQUARED = CONSERVATIVE_H * CONSERVATIVE_H;
    float H_SLOPE = CONSERVATIVE_H - 1.0f;
    float scaledAlbedo = 7.68f * clampedAlbedo;
    float root = ((CONSERVATIVE_H * sqrt(CONSERVATIVE_H_SQUARED + (scaledAlbedo * ((H_SLOPE * H_SLOPE) - 1.0f)))) - (scaledAlbedo * H_SLOPE)) / (CONSERVATIVE_H_SQUARED + ((scaledAlbedo * H_SLOPE) * H_SLOPE));
#line 148 "reference_subsurface.lusl"
    float absorption = root * (1.0f + ((0.1f * (1.0f - root)) * (1.0f - root)));
#line 150 "reference_subsurface.lusl"
    float absorptionSquared = absorption * absorption;
#line 152 "reference_subsurface.lusl"
    float DIFFUSION_RATE_SQUARED = 3.0f;
    float decayRate = min(1.0f, absorption * sqrt(DIFFUSION_RATE_SQUARED - (absorptionSquared * (4.1f + ((-2.905f) * absorptionSquared)))));
#line 158 "reference_subsurface.lusl"
    float internalReflection = exp((-5.204f) * absorption);
    float decay = exp((-decayRate) * opticalDepth);
#line 161 "reference_subsurface.lusl"
    float crossing = decay / (1.0f - ((internalReflection * decay) * decay));
#line 163 "reference_subsurface.lusl"
    float transientExcess = 0.05f + ((1.0f - decayRate) * (0.808f + ((-0.309f) * decayRate)));
#line 166 "reference_subsurface.lusl"
    float transmissionAmplitude = (decayRate * (3.452f + (decayRate * ((-1.984f) + (1.131f * decayRate))))) / transientExcess;
#line 172 "reference_subsurface.lusl"
    float transmissionTransient = exp((-(decayRate + transientExcess)) * opticalDepth) / (1.0f - internalReflection);
    float transmitted = max(0.0f, transmissionAmplitude * (crossing - transmissionTransient));
#line 175 "reference_subsurface.lusl"
    float reflectionLoss = decayRate * (4.016f + (decayRate * ((-3.715f) + (3.384f * decayRate))));
#line 179 "reference_subsurface.lusl"
    float reflectionRate = 1.777f + (0.272f * decayRate);
#line 181 "reference_subsurface.lusl"
    float reflectionTransient = (1.0f - (reflectionLoss / (1.0f - internalReflection))) * exp((-reflectionRate) * opticalDepth);
#line 183 "reference_subsurface.lusl"
    float reflected = clamp((1.0f - ((reflectionLoss * decay) * crossing)) - reflectionTransient, 0.0f, 1.0f);
#line 185 "reference_subsurface.lusl"
    if ((clampedAlbedo * (reflected + transmitted)) > 1.0f)
    {
        transmitted = (1.0f / clampedAlbedo) - reflected;
    }
#line 190 "reference_subsurface.lusl"
    float solidBlend = clamp((scaledThickness - 6.0f) / (8.0f - 6.0f), 0.0f, 1.0f);
#line 195 "reference_subsurface.lusl"
    float SMOOTHSTEP_SCALE = 3.0f;
    float slabWeight = 1.0f - ((solidBlend * solidBlend) * (SMOOTHSTEP_SCALE - (2.0f * solidBlend)));
    SubsurfaceSlabFractions fractions;
    fractions.Reflected = 1.0f - (slabWeight * (1.0f - reflected));
    fractions.Transmitted = slabWeight * transmitted;
    return fractions;
}
#line 203 "reference_subsurface.lusl"
float ComputeSlabProfileScale(float albedo, float thicknessWorld, float distanceWorld, float scaledThickness, bool isTransmission)
{
#line 209 "reference_subsurface.lusl"
    if ((thicknessWorld <= 0.0f) || (distanceWorld <= 0.0f))
    {
        return (isTransmission == true) ? 0.0f : 1.0f;
    }
    SubsurfaceSlabFractions fractions = EvaluateSubsurfaceSlab(albedo, scaledThickness);
    if (isTransmission == false)
    {
        return fractions.Reflected;
    }
    float radialThickness = thicknessWorld / distanceWorld;
    if (radialThickness >= SUBSURFACE_RADIUS_SCALE)
    {
        return 0.0f;
    }
    float nearTail = exp(-radialThickness) - (1.0f - SUBSURFACE_NEAR_CAPTURED);
    float farTail = exp((-radialThickness) / SUBSURFACE_FAR_DISTANCE_SCALE) - (1.0f - SUBSURFACE_FAR_CAPTURED);
    float tail = ((SUBSURFACE_NEAR_WEIGHT * nearTail) + ((1.0f - SUBSURFACE_NEAR_WEIGHT) * farTail)) / GetSubsurfaceCapturedEnergy();
#line 227 "reference_subsurface.lusl"
    return (tail > 0.0f) ? (min(tail, fractions.Transmitted) / tail) : 0.0f;
}
#line 231 "reference_subsurface.lusl"
uint VisitSubsurfaceHits(BvhRay ray, uint region, SubsurfaceProbeMode mode, uint stopIndex, out BvhHit outHit)
{
    outHit = LudusReferenceSubsurfaceZero0();
    outHit.Triangle = 4294967295u;
    outHit.DistanceWorld = (mode == SubsurfaceProbeMode::FindNearest) ? ray.MaximumDistanceWorld : 0.0f;
    outHit.Barycentric = float2(0.0f);
    outHit.HasExceededStack = false;
    uint visited = 0u;
    if ((Counts.y == 0u) || (ray.MaximumDistanceWorld <= 0.0f))
    {
#line 240 "reference_subsurface.lusl"
        return visited;
    }
#line 241 "reference_subsurface.lusl"
    uint stack[64];
    stack[0u] = 0u;
    uint pending = 1u;
    while (pending != 0u)
    {
        pending--;
        BvhNode node = LoadBvhNode(stack[pending]);
        if (IntersectBvhBox(ray, node.MinimumWorld, node.MaximumWorld, ray.MaximumDistanceWorld) == false)
        {
#line 249 "reference_subsurface.lusl"
            continue;
        }
#line 250 "reference_subsurface.lusl"
        if (node.Count == 0u)
        {
            if (pending > BVH_MAXIMUM_PENDING)
            {
                outHit.HasExceededStack = true;
                return visited;
            }
            bool isReversed = ray.DirectionWorld[node.SplitAxis] < 0.0f;
            stack[pending] = (isReversed == true) ? node.Left : node.Right;
            stack[pending + 1u] = (isReversed == true) ? node.Right : node.Left;
            pending += 2u;
            continue;
        }
        for (uint slot = node.First; slot < (node.First + node.Count); slot++)
        {
            uint triangle = GetBvhLeafTriangle(slot);
            float distanceWorld;
            float2 barycentric;
            if ((GetSubsurfaceRegion(triangle) != region) || (IntersectBvhTriangle(triangle, ray, ray.MaximumDistanceWorld, distanceWorld, barycentric) == false))
            {
                continue;
            }
#line 271 "reference_subsurface.lusl"
            bool isIndexedHit = (mode == SubsurfaceProbeMode::Select) && (visited == stopIndex);
            bool isNearest = (mode == SubsurfaceProbeMode::FindNearest) && ((distanceWorld < outHit.DistanceWorld) || ((distanceWorld == outHit.DistanceWorld) && (triangle < outHit.Triangle)));
#line 275 "reference_subsurface.lusl"
            if ((isIndexedHit == true) || (isNearest == true))
            {
                outHit.Triangle = triangle;
                outHit.DistanceWorld = distanceWorld;
                outHit.Barycentric = barycentric;
                if (isIndexedHit == true)
                {
#line 281 "reference_subsurface.lusl"
                    return visited;
                }
            }
#line 283 "reference_subsurface.lusl"
            visited++;
        }
    }
    return visited;
}
#line 290 "reference_subsurface.lusl"
BvhRay MakeSubsurfaceChord(float3 entryWorld, float3 radialWorld, float3 axisWorld, float sphereRadiusWorld)
{
    float radiusSquared = dot(radialWorld, radialWorld);
    float halfLength = sqrt(max(0.0f, (sphereRadiusWorld * sphereRadiusWorld) - radiusSquared));
    BvhRay ray;
    ray.OriginWorld = (entryWorld + radialWorld) + (axisWorld * halfLength);
    ray.DirectionWorld = -axisWorld;
    ray.MinimumDistanceWorld = 0.0f;
    ray.MaximumDistanceWorld = 2.0f * halfLength;
    return ray;
}
float3 GetSubsurfaceAxis(float3 normalWorld, uint axis)
{
    float3 tangentWorld = NormalizeOrZero(cross((abs(normalWorld.z) < SUBSURFACE_BASIS_POLE_COSINE) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f), normalWorld));
#line 305 "reference_subsurface.lusl"
    return (axis == 0u) ? normalWorld : ((axis == 1u) ? tangentWorld : cross(normalWorld, tangentWorld));
}
#line 310 "reference_subsurface.lusl"
SubsurfaceExit SampleSubsurfaceExit(uint entryTriangle, float3 entryWorld, float3 entryNormalWorld, float3 distanceWorld, float3 albedo, float4 randomsA, float2 randomsB)
{
#line 318 "reference_subsurface.lusl"
    SubsurfaceExit result;
    result.Outcome = SUBSURFACE_NULL;
    result.Triangle = 4294967295u;
    result.Barycentric = float2(0.0f);
    result.PositionWorld = float3(0.0f);
    result.Weight = float3(0.0f);
    uint region = GetSubsurfaceRegion(entryTriangle);
    uint channels = (((distanceWorld.x > 0.0f) ? 1u : 0u) + ((distanceWorld.y > 0.0f) ? 1u : 0u)) + ((distanceWorld.z > 0.0f) ? 1u : 0u);
    if ((((((region == 4294967295u) || (channels == 0u)) || (IsFiniteBits(entryWorld) == false)) || (IsFiniteBits(entryNormalWorld) == false)) || (IsFiniteBits(distanceWorld) == false)) || (IsFiniteBits(albedo) == false))
    {
#line 330 "reference_subsurface.lusl"
        result.Outcome = SUBSURFACE_INVALID;
        return result;
    }
    uint axis = (randomsA.x < SUBSURFACE_NORMAL_AXIS_PROBABILITY) ? 0u : ((randomsA.x < (SUBSURFACE_NORMAL_AXIS_PROBABILITY + SUBSURFACE_TANGENT_AXIS_PROBABILITY)) ? 1u : 2u);
#line 336 "reference_subsurface.lusl"
    float3 firstWorld = GetSubsurfaceAxis(entryNormalWorld, (axis + 1u) % SUBSURFACE_AXES);
    float3 secondWorld = GetSubsurfaceAxis(entryNormalWorld, (axis + 2u) % SUBSURFACE_AXES);
    uint selected = min(uint(randomsA.y * float(channels)), channels - 1u);
    float channelDistanceWorld = 0.0f;
    uint seen = 0u;
    for (uint channel = 0u; channel < 3u; channel++)
    {
        float value = distanceWorld[channel];
        if (value > 0.0f)
        {
            if (seen == selected)
            {
#line 347 "reference_subsurface.lusl"
                channelDistanceWorld = value;
            }
#line 348 "reference_subsurface.lusl"
            seen++;
        }
    }
    float nearProbability = (SUBSURFACE_NEAR_WEIGHT * SUBSURFACE_NEAR_CAPTURED) / GetSubsurfaceCapturedEnergy();
    bool isNear = randomsA.z < nearProbability;
    float decayWorld = (isNear == true) ? channelDistanceWorld : (SUBSURFACE_FAR_DISTANCE_SCALE * channelDistanceWorld);
    float captured = (isNear == true) ? SUBSURFACE_NEAR_CAPTURED : SUBSURFACE_FAR_CAPTURED;
    float radiusWorld = (-decayWorld) * log(1.0f - (randomsA.w * captured));
    float angle = (2.0f * PI) * randomsB.x;
    float largestDistanceWorld = max(max(distanceWorld.x, distanceWorld.y), distanceWorld.z);
    float sphereRadiusWorld = SUBSURFACE_RADIUS_SCALE * largestDistanceWorld;
    float3 radialWorld = ((firstWorld * cos(angle)) + (secondWorld * sin(angle))) * radiusWorld;
    BvhRay probe = MakeSubsurfaceChord(entryWorld, radialWorld, GetSubsurfaceAxis(entryNormalWorld, axis), sphereRadiusWorld);
#line 362 "reference_subsurface.lusl"
    BvhHit hit;
    uint count = VisitSubsurfaceHits(probe, region, SubsurfaceProbeMode::Count, 0u, hit);
    if (hit.HasExceededStack == true)
    {
        result.Outcome = SUBSURFACE_CAPACITY_EXCEEDED;
        return result;
    }
    if (count == 0u)
    {
#line 370 "reference_subsurface.lusl"
        return result;
    }
#line 371 "reference_subsurface.lusl"
    uint chosen = min(uint(randomsB.y * float(count)), count - 1u);
    VisitSubsurfaceHits(probe, region, SubsurfaceProbeMode::Select, chosen, hit);
    if ((hit.HasExceededStack == true) || (hit.Triangle == 4294967295u))
    {
        result.Outcome = (hit.HasExceededStack == true) ? SUBSURFACE_CAPACITY_EXCEEDED : SUBSURFACE_INVALID;
        return result;
    }
    result.Triangle = hit.Triangle;
    result.Barycentric = hit.Barycentric;
    float u = hit.Barycentric.x;
    float v = hit.Barycentric.y;
    result.PositionWorld = ((SceneValue(hit.Triangle * 16u).xyz * ((1.0f - u) - v)) + (SceneValue((hit.Triangle * 16u) + 1u).xyz * u)) + (SceneValue((hit.Triangle * 16u) + 2u).xyz * v);
#line 385 "reference_subsurface.lusl"
    float3 exitNormalWorld = SceneValue((hit.Triangle * 16u) + 8u).xyz;
#line 387 "reference_subsurface.lusl"
    float3 offsetWorld = result.PositionWorld - entryWorld;
    float density = 0.0f;
    for (uint other = 0u; other < SUBSURFACE_AXES; other++)
    {
        float3 axisWorld = GetSubsurfaceAxis(entryNormalWorld, other);
        float cosine = abs(dot(exitNormalWorld, axisWorld));
        if (cosine == 0.0f)
        {
#line 394 "reference_subsurface.lusl"
            continue;
        }
#line 395 "reference_subsurface.lusl"
        float3 otherRadialWorld = offsetWorld - (axisWorld * dot(offsetWorld, axisWorld));
        float3 profile = EvaluateSubsurfaceProfile(distanceWorld, length(otherRadialWorld));
        float channelDensity = ((profile.x + profile.y) + profile.z) / float(channels);
        if (channelDensity <= 0.0f)
        {
#line 399 "reference_subsurface.lusl"
            continue;
        }
#line 400 "reference_subsurface.lusl"
        uint otherCount = count;
        if (other != axis)
        {
            BvhHit counted;
            otherCount = VisitSubsurfaceHits(MakeSubsurfaceChord(entryWorld, otherRadialWorld, axisWorld, sphereRadiusWorld), region, SubsurfaceProbeMode::Count, 0u, counted);
#line 410 "reference_subsurface.lusl"
            if (counted.HasExceededStack == true)
            {
                result.Outcome = SUBSURFACE_CAPACITY_EXCEEDED;
                return result;
            }
        }
        if (otherCount != 0u)
        {
#line 417 "reference_subsurface.lusl"
            density += ((((other == 0u) ? SUBSURFACE_NORMAL_AXIS_PROBABILITY : SUBSURFACE_TANGENT_AXIS_PROBABILITY) * cosine) * channelDensity) / float(otherCount);
        }
    }
    float3 profile = EvaluateSubsurfaceProfile(distanceWorld, length(offsetWorld));
    if ((IsFiniteBits(density) == false) || (IsFiniteBits(profile) == false))
    {
        result.Outcome = SUBSURFACE_INVALID;
        return result;
    }
    if (density <= 0.0f)
    {
#line 427 "reference_subsurface.lusl"
        return result;
    }
#line 428 "reference_subsurface.lusl"
    BvhRay thicknessProbe;
    thicknessProbe.OriginWorld = entryWorld;
    thicknessProbe.DirectionWorld = -entryNormalWorld;
    thicknessProbe.MaximumDistanceWorld = largestDistanceWorld * 8.0f;
    thicknessProbe.MinimumDistanceWorld = largestDistanceWorld * 0.0001f;
    BvhHit opposite;
    VisitSubsurfaceHits(thicknessProbe, region, SubsurfaceProbeMode::FindNearest, 0u, opposite);
    if (opposite.HasExceededStack == true)
    {
        result.Outcome = SUBSURFACE_CAPACITY_EXCEEDED;
        return result;
    }
    float thicknessWorld = 0.0f;
    if (opposite.Triangle != 4294967295u)
    {
        float3 oppositeNormalWorld = SceneValue((opposite.Triangle * 16u) + 8u).xyz;
#line 446 "reference_subsurface.lusl"
        if (dot(oppositeNormalWorld, thicknessProbe.DirectionWorld) > 0.5f)
        {
#line 447 "reference_subsurface.lusl"
            thicknessWorld = opposite.DistanceWorld;
        }
    }
#line 449 "reference_subsurface.lusl"
    bool isTransmission = (dot(exitNormalWorld, entryNormalWorld) < 0.0f) && (dot(offsetWorld, entryNormalWorld) < 0.0f);
    float scaledThickness = thicknessWorld / largestDistanceWorld;
    float3 scale = float3(ComputeSlabProfileScale(albedo.x, thicknessWorld, distanceWorld.x, scaledThickness, isTransmission), ComputeSlabProfileScale(albedo.y, thicknessWorld, distanceWorld.y, scaledThickness, isTransmission), ComputeSlabProfileScale(albedo.z, thicknessWorld, distanceWorld.z, scaledThickness, isTransmission));
#line 455 "reference_subsurface.lusl"
    result.Weight = ((albedo * profile) * scale) / density;
    if (IsFiniteBits(result.Weight) == false)
    {
        result.Outcome = SUBSURFACE_INVALID;
        return result;
    }
    result.Outcome = (any(result.Weight > float3(0.0f)) == true) ? SUBSURFACE_EXIT : SUBSURFACE_NULL;
    return result;
}
#line 465 "reference_subsurface.lusl"
float3 TransportSubsurfaceView(float3 entryViewWorld, float3 entryNormalWorld, float3 exitNormalWorld)
{
    float cosine = dot(entryNormalWorld, exitNormalWorld);
    if ((1.0f + cosine) <= 1e-4f)
    {
        float3 tangentWorld = GetSubsurfaceAxis(entryNormalWorld, 1u);
        return (tangentWorld * (2.0f * dot(tangentWorld, entryViewWorld))) - entryViewWorld;
    }
    float3 axisWorld = cross(entryNormalWorld, exitNormalWorld);
    return ((entryViewWorld * cosine) + cross(axisWorld, entryViewWorld)) + (axisWorld * (dot(axisWorld, entryViewWorld) / (1.0f + cosine)));
}
#line 479 "reference_subsurface.lusl"
float ComputeSubsurfaceTransmission(float3 entryViewWorld, float3 lightWorld)
{
    float3 halfWorld = NormalizeOrZero(entryViewWorld + lightWorld);
    float oneMinus = 1.0f - clamp(dot(entryViewWorld, halfWorld), 0.0f, 1.0f);
    float square = oneMinus * oneMinus;
    float fresnel = SUBSURFACE_DIELECTRIC_REFLECTANCE + ((1.0f - SUBSURFACE_DIELECTRIC_REFLECTANCE) * ((square * square) * oneMinus));
#line 486 "reference_subsurface.lusl"
    return 1.0f - fresnel;
}
// clang-format on
