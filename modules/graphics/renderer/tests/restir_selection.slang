#include "prepared_categorical.slang"
#include "raster_bindings.slang"
#include "scene_shader_layout.h"

static const uint RESTIR_INITIAL_CANDIDATE_COUNT = 8;
static const uint CATEGORICAL_TEST_SCENARIOS = 8;
static const uint SELECTION_RECORD_COUNT = RESTIR_INITIAL_CANDIDATE_COUNT + 2;
static const uint CATEGORICAL_TEST_STRIDE = 104729;
static const uint SUBNORMAL_WEIGHT_BITS = 1;
static const uint LARGEST_WEIGHT_BITS = 0x7f7fffffu;
static const uint INFINITY_WEIGHT_BITS = 0x7f800000u;
static const uint NAN_WEIGHT_BITS = 0x7fc00000u;
#define LUDUS_EMITTER_SAMPLING_MODE_UNIFORM 0
#define LUDUS_EMITTER_SAMPLING_MODE_DISTANCE_WEIGHTED (1)
#define LUDUS_EMITTER_SAMPLING_MODE LUDUS_EMITTER_SAMPLING_MODE_DISTANCE_WEIGHTED
LUDUS_SHADER_BINDING(0) RWStructuredBuffer<uint4> Results;
LUDUS_SHADER_BINDING(1) StructuredBuffer<uint> UploadedWords;

// A deterministic scene facade isolates the production selector. Observed weight
// calls prove geometric evaluation is shared; returned PMFs are checked independently.
struct SceneContext
{
    uint Invocation;
    uint EmitterCount;
};
struct SurfaceHit
{
    float3 PositionWorld;
};
struct RayQueryContext
{
    bool HasFailed;
    uint Invocation;
    uint Dimension;
};
// Mirrors scene_shader.slang's FailSceneQuery; the test reads only HasFailed.
void FailSceneQuery(inout RayQueryContext queries, uint reason)
{
    queries.HasFailed = true;
}
uint GetEmitterCount(SceneContext scene)
{
    return scene.EmitterCount;
}
float ComputeSceneEmitterWeight(SceneContext scene, uint emitter, SurfaceHit receiver)
{
    const uint address = scene.Invocation * SELECTION_RECORD_COUNT;
    Results[address].w += 1;
    const uint scenario = scene.Invocation % CATEGORICAL_TEST_SCENARIOS;
    if (scenario == 1)
    {
        return 0;
    }
    if (scenario == 2)
    {
        return -1;
    }
    if (scenario == 3)
    {
        // WGSL constant expressions cannot hold NaN and Dawn rejects such a module; mask a runtime word into the bits.
        return asfloat(NAN_WEIGHT_BITS | (scene.Invocation & 0u));
    }
    if (scenario == 5)
    {
        return asfloat(emitter == 1 || emitter == 3 ? LARGEST_WEIGHT_BITS : emitter == 2 ? 0 : SUBNORMAL_WEIGHT_BITS);
    }
    if (scenario == 6)
    {
        return asfloat(emitter < 2 ? SUBNORMAL_WEIGHT_BITS + emitter : 0);
    }
    if (scenario == 7)
    {
        return asfloat(INFINITY_WEIGHT_BITS | (scene.Invocation & 0u));
    }
    return emitter == 1 ? 1 : emitter == 2 ? 3 : emitter == 4 ? 7 : 0;
}
float SampleUniformFloat01(inout RayQueryContext queries)
{
    const RandomAddress address = MakeRandomAddress(uint2(queries.Invocation, 0), 0, queries.Dimension++);
    return SampleRandomFloat01(uint2(1, 0), address);
}
uint SampleUniformUInt(inout RayQueryContext queries, uint minimumInclusive, uint maximumExclusive)
{
    const RandomAddress address = MakeRandomAddress(uint2(queries.Invocation, 0), 0, queries.Dimension++);
    uint value;
    if (TrySampleRandomBounded(uint2(1, 0), address, maximumExclusive - minimumInclusive, value) == false)
    {
        queries.HasFailed = true;
        return minimumInclusive;
    }
    return minimumInclusive + value;
}
#include "initial_emitter_sampling.slang"

[numthreads(64, 1, 1)] void ComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    SceneContext scene;
    scene.Invocation = dispatchThreadId.x;
    scene.EmitterCount = scene.Invocation % CATEGORICAL_TEST_SCENARIOS == 4 ? 17 : 5;
    SurfaceHit receiver = (SurfaceHit)0;
    RayQueryContext queries = (RayQueryContext)0;
    queries.Invocation = dispatchThreadId.x;
    InitialEmitterSelection selections[RESTIR_INITIAL_CANDIDATE_COUNT];
    const bool hasSelections = TrySelectInitialEmitters(scene, receiver, queries, selections);
    const uint address = scene.Invocation * SELECTION_RECORD_COUNT;
    Results[address].xyz = uint3(hasSelections ? 1 : 0, queries.HasFailed ? 1 : 0, queries.Dimension);
    const uint uploadedBase = (scene.Invocation % 2) * LUDUS_PREPARED_CATEGORICAL_WORD_COUNT;
    PreparedCategoricalTable uploaded;
    [unroll] for (uint word = 0; word < LUDUS_PREPARED_CATEGORICAL_WORD_COUNT; ++word)
    {
        uploaded.Words[word] = UploadedWords[uploadedBase + word];
    }
    for (uint candidate = 0; candidate < RESTIR_INITIAL_CANDIDATE_COUNT; ++candidate)
    {
        const uint sampleIndex = scene.Invocation * RESTIR_INITIAL_CANDIDATE_COUNT + candidate;
        const uint ticket = candidate == 0 ? 0
                            : candidate == 1
                                ? LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT - 1
                                : (sampleIndex * CATEGORICAL_TEST_STRIDE) % LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT;
        uint index = 0;
        const bool hasUploadSelection = TrySelectPreparedCategorical(uploaded, ticket, index);
        const uint uploadedIndex = hasUploadSelection == true ? index : LUDUS_PREPARED_CATEGORICAL_CAPACITY;
        Results[address + candidate + 1] = uint4(selections[candidate].EmitterIndex,
                                                 asuint(selections[candidate].SelectionPmf),
                                                 uploadedIndex,
                                                 asuint(EvaluatePreparedCategoricalPmf(uploaded, uploadedIndex)));
    }

    // Exercise the same preparation independently of random selection. The edge
    // PMFs include positive subnormal weights which a small histogram rarely draws.
    const uint scenario = scene.Invocation % CATEGORICAL_TEST_SCENARIOS;
    const uint subnormalScenario = 6;
    const uint wideScenario = 5;
    const uint rejectedScenario = 7;
    float weights[LUDUS_PREPARED_CATEGORICAL_CAPACITY] = {};
    weights[0] = asfloat(SUBNORMAL_WEIGHT_BITS);
    weights[1] = asfloat(scenario == subnormalScenario ? SUBNORMAL_WEIGHT_BITS + 1 : LARGEST_WEIGHT_BITS);
    weights[3] = scenario == subnormalScenario ? 0 : asfloat(LARGEST_WEIGHT_BITS);
    weights[4] = scenario == subnormalScenario ? 0 : asfloat(SUBNORMAL_WEIGHT_BITS);
    PreparedCategoricalTable prepared = uploaded;
    uint4 validation = uint4(0, 0, 0, 0);
    if (scenario == wideScenario || scenario == subnormalScenario)
    {
        const uint count = 5;
        const PreparedCategoricalStatus status = TryPrepareCategorical(weights, count, prepared);
        validation = uint4(uint(status),
                           asuint(EvaluatePreparedCategoricalPmf(prepared, 0)),
                           asuint(EvaluatePreparedCategoricalPmf(prepared, 1)),
                           asuint(EvaluatePreparedCategoricalPmf(prepared, 4)));
    }
    else if (scenario == rejectedScenario)
    {
        weights[1] = asfloat(NAN_WEIGHT_BITS | (scene.Invocation & 0u));
        const PreparedCategoricalStatus invalid = TryPrepareCategorical(weights, 2, prepared);
        const PreparedCategoricalStatus empty = TryPrepareCategorical(weights, 0, prepared);
        uint index = LUDUS_PREPARED_CATEGORICAL_CAPACITY;
        const bool hasInvalidTicket =
            TrySelectPreparedCategorical(prepared, LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT, index);
        const bool hasPreservedTable =
            EvaluatePreparedCategoricalPmf(prepared, 1) == EvaluatePreparedCategoricalPmf(uploaded, 1);
        prepared.Words[LUDUS_PREPARED_CATEGORICAL_VERSION_WORD] = 0;
        const bool hasIncompatibleTable = TrySelectPreparedCategorical(prepared, 0, index);
        const bool hasIncompatibleMass = EvaluatePreparedCategoricalPmf(prepared, 1) != 0;
        validation = uint4(uint(invalid),
                           uint(empty),
                           index,
                           uint(hasInvalidTicket == false && hasPreservedTable == true &&
                                hasIncompatibleTable == false && hasIncompatibleMass == false));
    }
    Results[address + SELECTION_RECORD_COUNT - 1] = validation;
}
