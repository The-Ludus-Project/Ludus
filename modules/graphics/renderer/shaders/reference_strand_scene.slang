#pragma once

#include "ray_bvh_box.slang"
#include "reference_strand_intersection.slang"
#include "renderer_reference_layout.h"

// Renderer-owned compact snapshot. The caller supplies the scene buffer read;
// the Word offsets are relative to the sequence's first word.
uint4 ReadReferenceStrandWord(uint index);

ReferenceStrandSpan LoadReferenceStrand(uint word)
{
    ReferenceStrandSpan span;
    const uint LAST_CONTROL = LUDUS_REFERENCE_STRAND_SPAN_WORDS - 1;
    for (uint i = 0; i < LUDUS_REFERENCE_STRAND_SPAN_WORDS; ++i)
        span.ControlWorld[i] = asfloat(ReadReferenceStrandWord(word + i).xyz);
    span.StartRadiusWorld = asfloat(ReadReferenceStrandWord(word).w);
    span.EndRadiusWorld = asfloat(ReadReferenceStrandWord(word + 1).w);
    span.Strand = ReadReferenceStrandWord(word + 2).w;
    span.Caps = ReadReferenceStrandWord(word + LAST_CONTROL).w;
    return span;
}

bool IntersectReferenceStrandBounds(in ReferenceStrandSpan span,
                                    in BvhRay ray,
                                    float closest,
                                    out float outEntryDistanceWorld)
{
    float3 lowerWorld = span.ControlWorld[0];
    float3 upperWorld = lowerWorld;
    for (uint i = 1; i < LUDUS_REFERENCE_STRAND_SPAN_WORDS; ++i)
    {
        lowerWorld = min(lowerWorld, span.ControlWorld[i]);
        upperWorld = max(upperWorld, span.ControlWorld[i]);
    }
    float radius = max(span.StartRadiusWorld, span.EndRadiusWorld);
    lowerWorld -= radius;
    upperWorld += radius;
    for (uint axis = 0; axis < 3; ++axis)
    {
        lowerWorld[axis] = ComputeStrandFloatDown(lowerWorld[axis]);
        upperWorld[axis] = -ComputeStrandFloatDown(-upperWorld[axis]);
    }
    return TryIntersectBvhBox(ray, lowerWorld, upperWorld, closest, outEntryDistanceWorld);
}

ReferenceStrandIntersection TraceReferenceStrandScene(uint firstWord,
                                                      in ReferenceStrandRay ray,
                                                      out ReferenceStrandHit outHit,
                                                      uint excludedPrimitive = LUDUS_REFERENCE_STRAND_NO_PRIMITIVE)
{
    uint4 header = ReadReferenceStrandWord(firstWord);
    outHit = (ReferenceStrandHit)0;
    if (header.y == 0)
        return ReferenceStrandIntersection::Miss;
    BvhRay boxRay = {ray.OriginWorld, ray.DirectionWorld, ray.MinimumDistanceWorld, ray.MaximumDistanceWorld};
    ReferenceStrandRay closest = ray;
    ReferenceStrandHit accepted = (ReferenceStrandHit)0;
    uint chosen = LUDUS_REFERENCE_STRAND_NO_PRIMITIVE;
    float unresolvedNear = ray.MaximumDistanceWorld;
    bool hasUnresolved = false;
    uint stack[LUDUS_REFERENCE_STACK_SIZE];
    stack[0] = 0;
    uint pending = 1;
    while (pending != 0)
    {
        uint node = stack[--pending];
        if (node >= header.y)
            return ReferenceStrandIntersection::Unresolved;
        uint nodeWord = firstWord + header.z + node * LUDUS_REFERENCE_STRAND_NODE_WORDS;
        uint4 minimum = ReadReferenceStrandWord(nodeWord);
        uint4 maximum = ReadReferenceStrandWord(nodeWord + 1);
        uint3 range = ReadReferenceStrandWord(nodeWord + 2).xyz;
        if (IntersectBvhBox(boxRay, asfloat(minimum.xyz), asfloat(maximum.xyz), closest.MaximumDistanceWorld) == false)
            continue;
        if (range.y == 0)
        {
            if (pending + 2 > LUDUS_REFERENCE_STACK_SIZE)
                return ReferenceStrandIntersection::Unresolved;
            bool isReversed = ray.DirectionWorld[range.z] < 0;
            stack[pending++] = isReversed == true ? minimum.w : maximum.w;
            stack[pending++] = isReversed == true ? maximum.w : minimum.w;
            continue;
        }
        for (uint i = range.x; i < range.x + range.y; ++i)
        {
            uint index = ReadReferenceStrandWord(firstWord + header.w + i).x;
            if (index >= header.x)
                return ReferenceStrandIntersection::Unresolved;
            if (index == excludedPrimitive)
                continue;
            ReferenceStrandSpan span = LoadReferenceStrand(firstWord + LUDUS_REFERENCE_STRAND_HEADER_WORDS +
                                                           index * LUDUS_REFERENCE_STRAND_SPAN_WORDS);
            float primitiveNear;
            if (IntersectReferenceStrandBounds(span, boxRay, closest.MaximumDistanceWorld, primitiveNear) == false)
                continue;
            ReferenceStrandHit hit;
            ReferenceStrandIntersection result = IntersectReferenceStrand(span, closest, hit);
            if (result == ReferenceStrandIntersection::Unresolved)
            {
                hasUnresolved = true;
                unresolvedNear = min(unresolvedNear, ComputeStrandFloatDown(primitiveNear));
            }
            else if (result == ReferenceStrandIntersection::Hit &&
                     (hit.DistanceWorld < closest.MaximumDistanceWorld || index < chosen))
            {
                accepted = hit;
                accepted.Primitive = index;
                closest.MaximumDistanceWorld = hit.DistanceWorld;
                chosen = index;
            }
        }
    }
    if (hasUnresolved == true && unresolvedNear <= closest.MaximumDistanceWorld)
        return ReferenceStrandIntersection::Unresolved;
    if (chosen == LUDUS_REFERENCE_STRAND_NO_PRIMITIVE)
        return ReferenceStrandIntersection::Miss;
    outHit = accepted;
    return ReferenceStrandIntersection::Hit;
}
