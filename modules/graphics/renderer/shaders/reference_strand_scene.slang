// Generated from reference_strand_scene.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Renderer-owned compact snapshot. The caller supplies the scene buffer read;
// the Word offsets are relative to the sequence's first word.
uint4 ReadReferenceStrandWord(uint index);
#include "ray_bvh_box.slang"
#include "reference_strand_intersection.slang"
#include "renderer_reference_layout.h"
ReferenceStrandHit LudusReferenceStrandSceneZero0()
{
    ReferenceStrandHit value;
    value.TangentWorld = float3(0.0f);
    value.NormalWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.Parameter = 0.0f;
    value.SignedOffset = 0.0f;
    value.Strand = 0u;
    value.Primitive = 0u;
    value.IsCap = false;
    return value;
}
BvhRay LudusReferenceStrandSceneInit1(float3 luslParameter0, float3 luslParameter1, float luslParameter2, float luslParameter3)
{
    BvhRay value;
    value.OriginWorld = luslParameter0;
    value.DirectionWorld = luslParameter1;
    value.MinimumDistanceWorld = luslParameter2;
    value.MaximumDistanceWorld = luslParameter3;
    return value;
}
#line 1 "reference_strand_scene.lusl"
static const uint STRAND_SCENE_CONTROL_POINTS = 4u;
#line 4 "reference_strand_scene.lusl"
static const uint REFERENCE_STRAND_SCENE_REFERENCE_STACK_SIZE = 64u;
#line 77 "reference_strand_scene.lusl"
ReferenceStrandSpan LoadReferenceStrand(uint word)
{
    ReferenceStrandSpan span;
    uint LAST_CONTROL = 3u;
    for (uint i = 0u; i < 4u; i++)
    {
        span.ControlWorld[i] = asfloat(ReadReferenceStrandWord(word + i).xyz);
    }
    span.StartRadiusWorld = asfloat(ReadReferenceStrandWord(word).w);
    span.EndRadiusWorld = asfloat(ReadReferenceStrandWord(word + 1u).w);
    span.Strand = ReadReferenceStrandWord(word + 2u).w;
    span.Caps = ReadReferenceStrandWord(word + LAST_CONTROL).w;
    return span;
}
#line 92 "reference_strand_scene.lusl"
bool IntersectReferenceStrandBounds(ReferenceStrandSpan span, BvhRay ray, float closest, out float outEntryDistanceWorld)
{
#line 97 "reference_strand_scene.lusl"
    float3 lowerWorld = span.ControlWorld[0u];
    float3 upperWorld = lowerWorld;
    for (uint i = 1u; i < 4u; i++)
    {
        lowerWorld = min(lowerWorld, span.ControlWorld[i]);
        upperWorld = max(upperWorld, span.ControlWorld[i]);
    }
    float radius = max(span.StartRadiusWorld, span.EndRadiusWorld);
    lowerWorld -= radius;
    upperWorld += radius;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        lowerWorld[axis] = ComputeStrandFloatDown(lowerWorld[axis]);
        upperWorld[axis] = -ComputeStrandFloatDown(-upperWorld[axis]);
    }
    return TryIntersectBvhBox(ray, lowerWorld, upperWorld, closest, outEntryDistanceWorld);
}
#line 115 "reference_strand_scene.lusl"
ReferenceStrandIntersection TraceReferenceStrandScene(uint firstWord, ReferenceStrandRay ray, out ReferenceStrandHit outHit, uint excludedPrimitive)
{
#line 120 "reference_strand_scene.lusl"
    uint4 header = ReadReferenceStrandWord(firstWord);
    outHit = LudusReferenceStrandSceneZero0();
    if (header.y == 0u)
    {
        return ReferenceStrandIntersection::Miss;
    }
    BvhRay boxRay = LudusReferenceStrandSceneInit1(ray.OriginWorld, ray.DirectionWorld, ray.MinimumDistanceWorld, ray.MaximumDistanceWorld);
    ReferenceStrandRay closest = ray;
    ReferenceStrandHit accepted = LudusReferenceStrandSceneZero0();
    uint chosen = 4294967295u;
    float unresolvedNear = ray.MaximumDistanceWorld;
    bool hasUnresolved = false;
    uint stack[64];
    stack[0u] = 0u;
    uint pending = 1u;
    while (pending != 0u)
    {
        pending--;
        uint node = stack[pending];
        if (node >= header.y)
        {
            return ReferenceStrandIntersection::Unresolved;
        }
        uint nodeWord = (firstWord + header.z) + (node * 3u);
        uint4 minimum = ReadReferenceStrandWord(nodeWord);
        uint4 maximum = ReadReferenceStrandWord(nodeWord + 1u);
        uint3 range = ReadReferenceStrandWord(nodeWord + 2u).xyz;
        if (IntersectBvhBox(boxRay, asfloat(minimum.xyz), asfloat(maximum.xyz), closest.MaximumDistanceWorld) == false)
        {
            continue;
        }
        if (range.y == 0u)
        {
            if ((pending + 2u) > 64u)
            {
                return ReferenceStrandIntersection::Unresolved;
            }
            bool isReversed = ray.DirectionWorld[range.z] < 0.0f;
            stack[pending] = (isReversed == true) ? minimum.w : maximum.w;
            pending++;
            stack[pending] = (isReversed == true) ? maximum.w : minimum.w;
            pending++;
            continue;
        }
        for (uint i = range.x; i < (range.x + range.y); i++)
        {
            uint index = ReadReferenceStrandWord((firstWord + header.w) + i).x;
            if (index >= header.x)
            {
                return ReferenceStrandIntersection::Unresolved;
            }
            if (index == excludedPrimitive)
            {
                continue;
            }
            ReferenceStrandSpan span = LoadReferenceStrand((firstWord + 1u) + (index * 4u));
#line 177 "reference_strand_scene.lusl"
            float primitiveNear;
            if (IntersectReferenceStrandBounds(span, boxRay, closest.MaximumDistanceWorld, primitiveNear) == false)
            {
                continue;
            }
            ReferenceStrandHit candidateHit;
            ReferenceStrandIntersection result = IntersectReferenceStrand(span, closest, candidateHit);
            if (result == ReferenceStrandIntersection::Unresolved)
            {
                hasUnresolved = true;
                unresolvedNear = min(unresolvedNear, ComputeStrandFloatDown(primitiveNear));
            }
            else
            {
#line 189 "reference_strand_scene.lusl"
                if ((result == ReferenceStrandIntersection::Hit) && ((candidateHit.DistanceWorld < closest.MaximumDistanceWorld) || (index < chosen)))
                {
#line 192 "reference_strand_scene.lusl"
                    accepted = candidateHit;
                    accepted.Primitive = index;
                    closest.MaximumDistanceWorld = candidateHit.DistanceWorld;
                    chosen = index;
                }
            }
        }
    }
#line 199 "reference_strand_scene.lusl"
    if ((hasUnresolved == true) && (unresolvedNear <= closest.MaximumDistanceWorld))
    {
        return ReferenceStrandIntersection::Unresolved;
    }
    if (chosen == 4294967295u)
    {
        return ReferenceStrandIntersection::Miss;
    }
    outHit = accepted;
    return ReferenceStrandIntersection::Hit;
}
#line 211 "reference_strand_scene.lusl"
ReferenceStrandIntersection TraceReferenceStrandScene(uint firstWord, ReferenceStrandRay ray, out ReferenceStrandHit outHit)
{
#line 215 "reference_strand_scene.lusl"
    return TraceReferenceStrandScene(firstWord, ray, outHit, 4294967295u);
}
// clang-format on
