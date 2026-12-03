#pragma once
// Include after emitter_sampling.slang and the scene-query interface.

// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4e,
// Appendix A.2, "Reservoir Sampling":
// https://www.pbr-book.org/4ed/Sampling_Algorithms/Reservoir_Sampling
// Adapt independent single-item weighted reservoirs to one shared emitter stream.
// Each candidate still selects emitter e with probability weight(e) / totalWeight;
// only receiver-dependent geometric weight evaluation is shared, never selection coins.
struct InitialEmitterSelection
{
    uint EmitterIndex;
    float SelectionPmf;
};

#if LUDUS_EMITTER_SAMPLING_MODE == LUDUS_EMITTER_SAMPLING_MODE_DISTANCE_WEIGHTED
// The invocation owns the table. Its weights depend on this exact receiver and scene view.
bool TrySelectInitialEmitterPrepared(SceneContext scene,
                                     SurfaceHit receiver,
                                     uint emitterCount,
                                     inout RayQueryContext queries,
                                     inout InitialEmitterSelection inoutSelections[RESTIR_INITIAL_CANDIDATE_COUNT])
{
    float weights[LUDUS_PREPARED_CATEGORICAL_CAPACITY];
    [loop] for (uint emitter = 0; emitter < emitterCount; ++emitter)
    {
        weights[emitter] = ComputeSceneEmitterWeight(scene, emitter, receiver);
    }
    PreparedCategoricalTable table = (PreparedCategoricalTable)0;
    const PreparedCategoricalStatus status = TryPrepareCategorical(weights, emitterCount, table);
    if (status == PreparedCategoricalStatus::Invalid)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_WEIGHT);
    }
    if (status != PreparedCategoricalStatus::Ready)
    {
        return false;
    }

    [unroll] for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
    {
        const float randomValue = SampleUniformFloat01(queries);
        if (queries.HasFailed == true)
        {
            return false;
        }
        const uint ticket = uint(randomValue * float(LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT));
        uint emitter = 0;
        if (TrySelectPreparedCategorical(table, ticket, emitter) == false)
        {
            FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_WEIGHT);
            return false;
        }
        inoutSelections[candidate].EmitterIndex = emitter;
        inoutSelections[candidate].SelectionPmf = EvaluatePreparedCategoricalPmf(table, emitter);
    }
    return true;
}

#endif

bool TrySelectInitialEmitters(SceneContext scene,
                              SurfaceHit receiver,
                              inout RayQueryContext queries,
                              out InitialEmitterSelection outSelections[RESTIR_INITIAL_CANDIDATE_COUNT])
{
    [unroll] for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
    {
        outSelections[candidate] = (InitialEmitterSelection)0;
    }
    const uint emitterCount = GetEmitterCount(scene);
    if (emitterCount == 0)
    {
        return false;
    }
#if defined(LUDUS_DEBUG_LIGHT_SOURCE_INDEX)
    [unroll] for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
    {
        outSelections[candidate].EmitterIndex = uint(LUDUS_DEBUG_LIGHT_SOURCE_INDEX) % emitterCount;
        outSelections[candidate].SelectionPmf = 1;
    }
#elif LUDUS_EMITTER_SAMPLING_MODE == LUDUS_EMITTER_SAMPLING_MODE_UNIFORM
    [unroll] for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
    {
        outSelections[candidate].EmitterIndex = SampleUniformUInt(queries, 0u, emitterCount);
        outSelections[candidate].SelectionPmf = 1.0f / float(emitterCount);
    }
#else
    if (emitterCount <= LUDUS_PREPARED_CATEGORICAL_CAPACITY)
    {
        return TrySelectInitialEmitterPrepared(scene, receiver, emitterCount, queries, outSelections);
    }
    float totalWeight = 0;
    [loop] for (uint emitter = 0; emitter < emitterCount; ++emitter)
    {
        // This can visit every triangle of the emitter. Evaluate it once per receiver,
        // rather than once for each initial candidate. Storage is bounded by candidates,
        // so large emitter sets require no fixed-size cache or changed proposal fallback.
        const float weight = ComputeSceneEmitterWeight(scene, emitter, receiver);
        if (isfinite(weight) == false || weight < 0)
        {
            FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_WEIGHT);
            return false;
        }
        if (weight == 0)
        {
            continue;
        }
        totalWeight += weight;
        if (isfinite(totalWeight) == false)
        {
            FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_WEIGHT);
            return false;
        }
        const float replacementProbability = weight / totalWeight;
        [unroll] for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
        {
            const float randomValue = SampleUniformFloat01(queries);
            if (queries.HasFailed == true)
            {
                return false;
            }
            if (randomValue < replacementProbability)
            {
                outSelections[candidate].EmitterIndex = emitter;
                // Retain the selected weight until the complete stream's normalization.
                outSelections[candidate].SelectionPmf = weight;
            }
        }
    }
    if (totalWeight <= 0)
    {
        return false;
    }
    [unroll] for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
    {
        outSelections[candidate].SelectionPmf /= totalWeight;
    }
#endif
    return queries.HasFailed == false;
}
