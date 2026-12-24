void RecordPathDecision(uint bounce,
                        RayPathTerm term,
                        RayPathDecision decision,
                        float3 throughput,
                        float3 contribution,
                        RayPathLobe lobe,
                        RayPathMeasure measure,
                        float probability,
                        float competitor,
                        float weight,
                        uint dimension,
                        float randomValue)
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    uint base = ReserveRayPathEvent(LUDUS_RAY_PATH_KIND_ESTIMATOR,
                                    decision == RayPathDecision::Failure ? LUDUS_RAY_PATH_OUTCOME_FAILURE
                                                                         : LUDUS_RAY_PATH_OUTCOME_MISS);
    if (base == 0)
        return;
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_BOUNCE_WORD] = bounce;
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_TERM_WORD] = uint(term);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_MEASURE_WORD] = uint(measure);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_LOBE_WORD] = uint(lobe);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_DECISION_WORD] = uint(decision);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_PROBABILITY_WORD] = asuint(probability);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_COMPETITOR_WORD] = asuint(competitor);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_WEIGHT_WORD] = asuint(weight);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_DIMENSION_WORD] = dimension;
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_RANDOM_WORD] = asuint(randomValue);
    for (uint axis = 0; axis < 3; ++axis)
    {
        rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_THROUGHPUT_WORD + axis] = asuint(throughput[axis]);
        rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_CONTRIBUTION_WORD + axis] = asuint(contribution[axis]);
    }
#endif
}
/// Publish an already resolved persistent estimator. With Accumulate, its current
/// ratio replaces the previous ratio and the node's limit counts invocations.
/// Ordinary ray samples must return radiance without calling this function.
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
float3 ResolveGraphRadiance(float3 radiance)
{
    graphRadianceIsResolved = true;
    return radiance;
}
#endif

#ifdef LUDUS_ATMOSPHERE_SKY_BINDING
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_SKY_BINDING)
StructuredBuffer<float4> LudusAtmosphereSky LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_SKY_BINDING);
#endif

#ifdef LUDUS_AERIAL_PERSPECTIVE_BINDING
LUDUS_SHADER_BINDING(LUDUS_AERIAL_PERSPECTIVE_BINDING)
StructuredBuffer<float4> LudusAerialPerspective LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_AERIAL_PERSPECTIVE_BINDING);
#endif
