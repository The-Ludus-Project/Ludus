LUDUS_SHADER_BINDING(LUDUS_DDGI_QUERY_SLOT) RaytracingAccelerationStructure rayScene;
LUDUS_SHADER_BINDING(LUDUS_DDGI_INPUT_SLOT) StructuredBuffer<float4> probeInputs;
LUDUS_SHADER_BINDING(LUDUS_DDGI_OUTPUT_SLOT) RWStructuredBuffer<float4> probeField;
LUDUS_SHADER_BINDING(LUDUS_DDGI_SCHEDULE_SLOT) StructuredBuffer<uint2> probeSchedule;

bool TraceProbeHit(float3 originWorld,
                   float3 directionWorld,
                   float rangeWorld,
                   out float outDistanceWorld,
                   out uint outPrimitive,
                   out float2 outBarycentric)
{
    outPrimitive = 0;
    outBarycentric = float2(0);
    RayDesc ray;
    ray.Origin = originWorld;
    ray.Direction = directionWorld;
    ray.TMin = RAY_BIAS_METRES;
    ray.TMax = rangeWorld;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(rayScene, RAY_FLAG_FORCE_OPAQUE, INSTANCE_MASK, ray);
    while (query.Proceed() == true)
    {
    }
    outDistanceWorld = rangeWorld;
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        return false;
    outDistanceWorld = query.CommittedRayT();
    outPrimitive = query.CommittedPrimitiveIndex();
    outBarycentric = query.CommittedTriangleBarycentrics();
    return true;
}
bool IsProbeLightVisible(float3 originWorld, float3 directionWorld, float rangeWorld)
{
    RayDesc ray;
    ray.Origin = originWorld;
    ray.Direction = directionWorld;
    ray.TMin = RAY_BIAS_METRES;
    ray.TMax = rangeWorld;
    RayQuery<RAY_FLAG_NONE> shadow;
    shadow.TraceRayInline(rayScene,
                          RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH,
                          INSTANCE_MASK,
                          ray);
    while (shadow.Proceed() == true)
    {
    }
    return shadow.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}
