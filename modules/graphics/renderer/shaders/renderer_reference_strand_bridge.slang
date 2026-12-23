// Generated from renderer_reference_strand_bridge.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off

#include "reference_fiber.slang"
#include "reference_strand_scene.slang"
#include "renderer_reference_bindings.slang"
ReferenceStrandStep LudusRendererReferenceStrandBridgeZero0()
{
    ReferenceStrandStep value;
    value.Status = 0u;
    value.Primitive = 0u;
    value.PositionWorld = float3(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.Weight = float3(0.0f);
    value.HasSample = false;
    return value;
}
ReferenceStrandRay LudusRendererReferenceStrandBridgeInit1(float3 luslParameter0, float3 luslParameter1, float luslParameter2, float luslParameter3)
{
    ReferenceStrandRay value;
    value.OriginWorld = luslParameter0;
    value.DirectionWorld = luslParameter1;
    value.MinimumDistanceWorld = luslParameter2;
    value.MaximumDistanceWorld = luslParameter3;
    return value;
}
#line 75 "renderer_reference_strand_bridge.lusl"
uint4 ReadReferenceStrandWord(uint index)
{
    return sceneWords[index];
}
#line 80 "renderer_reference_strand_bridge.lusl"
struct ReferenceStrandStep
{
    uint Status;
    uint Primitive;
    float3 PositionWorld;
    float3 DirectionWorld;
    float3 Weight;
    bool HasSample;
};
#line 90 "renderer_reference_strand_bridge.lusl"
ReferenceStrandStep SampleReferenceStrandStep(BvhRay ray, uint excludedPrimitive, float4 draws)
{
    ReferenceStrandStep step = LudusRendererReferenceStrandBridgeZero0();
    ReferenceStrandRay strandRay = LudusRendererReferenceStrandBridgeInit1(ray.OriginWorld, ray.DirectionWorld, ray.MinimumDistanceWorld, ray.MaximumDistanceWorld);
    ReferenceStrandHit hit;
    ReferenceStrandIntersection result = TraceReferenceStrandScene(Tile.y, strandRay, hit, excludedPrimitive);
    step.Status = uint(result);
    if ((result != ReferenceStrandIntersection::Hit) || (hit.IsCap == true))
    {
#line 98 "renderer_reference_strand_bridge.lusl"
        return step;
    }
#line 99 "renderer_reference_strand_bridge.lusl"
    float4 absorptionIndex = asfloat(sceneWords[Tile.z]);
    float4 optics = asfloat(sceneWords[Tile.z + 1u]);
    ReferenceFiberParameters material;
    material.Absorption = absorptionIndex.xyz;
    material.Index = absorptionIndex.w;
    material.Variance = optics.x;
    material.AzimuthalScale = optics.y;
    material.TiltRadians = optics.z;
    float3 viewWorld = -ray.DirectionWorld;
    float3 transverseWorld = viewWorld - (hit.TangentWorld * dot(viewWorld, hit.TangentWorld));
    float3 facingWorld;
    if (dot(transverseWorld, transverseWorld) != 0.0f)
    {
#line 111 "renderer_reference_strand_bridge.lusl"
        facingWorld = normalize(transverseWorld);
    }
    else
    {
#line 114 "renderer_reference_strand_bridge.lusl"
        float3 unusedWorld;
        MakeOrthonormalBasis(hit.TangentWorld, facingWorld, unusedWorld);
    }
    float3 bitangentWorld = cross(hit.TangentWorld, facingWorld);
    float3 viewTangent = float3(dot(viewWorld, hit.TangentWorld), dot(viewWorld, facingWorld), 0.0f);
    ReferenceFiberSample scatter = SampleReferenceFiber(material, hit.SignedOffset, viewTangent, draws);
    step.PositionWorld = ray.OriginWorld + (ray.DirectionWorld * hit.DistanceWorld);
    step.DirectionWorld = normalize(((hit.TangentWorld * scatter.DirectionTangent.x) + (facingWorld * scatter.DirectionTangent.y)) + (bitangentWorld * scatter.DirectionTangent.z));
#line 124 "renderer_reference_strand_bridge.lusl"
    step.Weight = scatter.Weight;
    step.Primitive = hit.Primitive;
    step.HasSample = scatter.Pdf > 0.0f;
    return step;
}
// clang-format on
