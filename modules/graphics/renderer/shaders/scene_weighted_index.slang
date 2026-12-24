uint SampleSceneWeightedIndex<let WeightCount : int>(inout RayQueryContext queries, in float weights[WeightCount])
{
    const float randomValue = SampleUniformFloat01(queries);
    if (queries.HasFailed == true)
        return SCENE_INVALID_INDEX;

    uint index;
    if (TrySampleWeightedIndex(weights, randomValue, index) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SCENE_INVALID_INDEX;
    }
    return index;
}
/// Draw a weighted index from two vector components using the array overload's stream and failure contract.
uint SampleSceneWeightedIndex(inout RayQueryContext queries, in float2 weights)
{
    return SampleSceneWeightedIndex(queries, float[2](weights.x, weights.y));
}
/// Draw a weighted index from three vector components using the array overload's stream and failure contract.
uint SampleSceneWeightedIndex(inout RayQueryContext queries, in float3 weights)
{
    return SampleSceneWeightedIndex(queries, float[3](weights.x, weights.y, weights.z));
}
/// Draw a weighted index from four vector components using the array overload's stream and failure contract.
uint SampleSceneWeightedIndex(inout RayQueryContext queries, in float4 weights)
{
    return SampleSceneWeightedIndex(queries, float[4](weights.x, weights.y, weights.z, weights.w));
}
