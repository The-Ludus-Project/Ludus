#pragma once

#include "reference_fiber.slang"
#include "reference_strand_scene.slang"
#include "renderer_reference_bindings.slang"

uint4 ReadReferenceStrandWord(uint index)
{
    return sceneWords[index];
}

struct ReferenceStrandStep
{
    uint Status;
    uint Primitive;
    float3 PositionWorld;
    float3 DirectionWorld;
    float3 Weight;
    bool HasSample;
};

ReferenceStrandStep SampleReferenceStrandStep(in BvhRay ray, uint excludedPrimitive, in float4 draws)
{
    ReferenceStrandStep step = (ReferenceStrandStep)0;
    ReferenceStrandRay strandRay = {ray.OriginWorld,
                                    ray.DirectionWorld,
                                    ray.MinimumDistanceWorld,
                                    ray.MaximumDistanceWorld};
    ReferenceStrandHit hit;
    ReferenceStrandIntersection result = TraceReferenceStrandScene(Tile.y, strandRay, hit, excludedPrimitive);
    step.Status = uint(result);
    if (result != ReferenceStrandIntersection::Hit || hit.IsCap == true)
        return step;
    float4 absorptionIndex = asfloat(sceneWords[Tile.z]);
    float4 optics = asfloat(sceneWords[Tile.z + 1]);
    ReferenceFiberParameters material;
    material.Absorption = absorptionIndex.xyz;
    material.Index = absorptionIndex.w;
    material.Variance = optics.x;
    material.AzimuthalScale = optics.y;
    material.TiltRadians = optics.z;
    float3 viewWorld = -ray.DirectionWorld;
    float3 transverseWorld = viewWorld - hit.TangentWorld * dot(viewWorld, hit.TangentWorld);
    float3 facingWorld;
    if (dot(transverseWorld, transverseWorld) != 0)
        facingWorld = normalize(transverseWorld);
    else
    {
        float3 unusedWorld;
        MakeOrthonormalBasis(hit.TangentWorld, facingWorld, unusedWorld);
    }
    float3 bitangentWorld = cross(hit.TangentWorld, facingWorld);
    float3 viewTangent = float3(dot(viewWorld, hit.TangentWorld), dot(viewWorld, facingWorld), 0);
    ReferenceFiberSample scatter = SampleReferenceFiber(material, hit.SignedOffset, viewTangent, draws);
    step.PositionWorld = ray.OriginWorld + ray.DirectionWorld * hit.DistanceWorld;
    step.DirectionWorld =
        normalize(hit.TangentWorld * scatter.DirectionTangent.x + facingWorld * scatter.DirectionTangent.y +
                  bitangentWorld * scatter.DirectionTangent.z);
    step.Weight = scatter.Weight;
    step.Primitive = hit.Primitive;
    step.HasSample = scatter.Pdf > 0;
    return step;
}
