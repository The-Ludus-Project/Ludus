#define LUDUS_RENDER_GRAPH_RAY_PIPELINE 1
#define LUDUS_SOFTWARE_RAY_TRAVERSAL 1
float3 EvaluateGraphRay(uint pixel);
#include "metropolis_parity_layout.h"
#include "renderer_gpu_preview.slang"
#include "scene_shader.slang"

static const uint MH_SCATTERING_DEPTH = 3;
static const uint MH_BURN_IN = 32;
static const float JR_RESTORATION_SCALE = 1;
static const float MH_LARGE_STEP_PROBABILITY = 0.3f;
static const float MH_SMALL_STEP_RADIUS = 0.05f;
static const float MH_TARGET_FLOOR = 1;
LUDUS_SHADER_BINDING(6) RWStructuredBuffer<uint4> Chains;
LUDUS_SHADER_BINDING(7) RWStructuredBuffer<uint4> Films;
LUDUS_SHADER_BINDING(8) RWStructuredBuffer<uint4> Results;
#define LUDUS_MH_PARITY_TEST 1
#include "chain.slang"

float3 EvaluateGraphRay(uint pixel)
{
    return float3(0);
}

[numthreads(LUDUS_MH_PARITY_GROUP_SIZE, 1, 1)] void MetropolisParityMain(uint3 dispatchPixel : SV_DispatchThreadID) {
    bool isJumpRestore = Sampling.z != 0;
    uint pixel = dispatchPixel.x;
    if (pixel >= LUDUS_MH_PARITY_INVOCATIONS)
        return;
    SceneContext scene;
    scene.Version = SCENE_INTERFACE_VERSION;
    scene.Generation = uint2(1, 0);
    scene.Representations = SCENE_REPRESENTATION_TRIANGLES;
    RayLaunch launch = (RayLaunch)0;
    launch.PositionPixel = uint2(pixel, 0);
    launch.ExtentPixel = uint2(LUDUS_MH_PARITY_INVOCATIONS, 1);
    launch.CameraClipToWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
    // Odd pixels miss the floor through a shorter camera interval, exercising primary environment emission.
    launch.CameraClipToWorld[2][2] = pixel % 2 == 1 ? 0.25f : 1;
    launch.CameraClipToEye = launch.CameraClipToWorld; // The eye is the world origin.
    launch.IsOrthographic = true;
    launch.Seed = Sampling.xy;
    float3 radiances[MH_ESTIMATOR_COUNT];
    uint failures[MH_ESTIMATOR_COUNT];
    [unroll] for (uint estimator = 0; estimator < MH_ESTIMATOR_COUNT; ++estimator)
    {
        radiances[estimator] = float3(0);
        failures[estimator] = 0;
    }
    [loop] for (uint iteration = 0; iteration < LUDUS_MH_PARITY_ITERATIONS; ++iteration)
    {
        launch.SampleIndex = iteration;
        [unroll] for (uint pass = 0; pass < MH_ESTIMATOR_COUNT; ++pass)
        {
            // Production order: RB advances the common chain, then standard and waste recycling resolve it.
            uint estimator = pass == 0 ? MH_RAO_BLACKWELL : pass - 1;
            RayQueryContext queries = (RayQueryContext)0;
            queries.MaximumSurfaceQueries = 8;
            radiances[estimator] =
                pass == 0 ? AdvanceMetropolisChain(Chains, Films, scene, launch, queries, estimator, isJumpRestore)
                          : AdvanceMetropolisChain(Chains, Films, scene, launch, queries, estimator);
            failures[estimator] += queries.HasFailed == true ? 1 : 0;
        }
    }
    [unroll] for (uint estimator = 0; estimator < MH_ESTIMATOR_COUNT; ++estimator)
        Results[pixel * LUDUS_MH_PARITY_RESULT_WORDS + estimator] =
            uint4(asuint(radiances[estimator]), failures[estimator]);
    // A rejected proposal must not publish chain identity or weighted film state.
    uint chainBase = pixel * MH_RECORD_WORDS;
    uint filmBase = pixel * LUDUS_MH_FILM_WORDS;
    uint4 previousIdentity = Chains[chainBase + MH_IDENTITY_WORD];
    uint4 previousFilm = Films[filmBase];
    PrimarySamples primary;
    [unroll] for (uint dimension = 0; dimension < MH_PRIMARY_DIMENSIONS; ++dimension) primary.Values[dimension] =
        asfloat(Chains[chainBase + dimension / MH_COMPONENTS_PER_WORD][dimension % MH_COMPONENTS_PER_WORD]);
    RayQueryContext aovQueries = (RayQueryContext)0;
    aovQueries.MaximumSurfaceQueries = 8;
    MetropolisPathAovs aovs;
    EvaluateMetropolisPath(scene, GenerateMetropolisCameraRay(launch, primary), primary, aovQueries, aovs);
    uint resultBase = pixel * LUDUS_MH_PARITY_RESULT_WORDS;
    // Intrinsic-free primitive parity is exact, independently of path visibility
    // or the numerical tolerance for transport. Pixel 2 distinguishes fused math.
    // Keep the ticket dynamic so the compiler cannot constant-fold the product
    // before deciding whether the primary-sample multiply/add may contract.
    float mutationTicket = asfloat(Sampling.w);
    float mutated;
    bool isMutationValid = TryMutateMetropolisPrimary((float(pixel) + 0.5f) / LUDUS_MH_PARITY_INVOCATIONS,
                                                      mutationTicket,
                                                      MH_SMALL_STEP_RADIUS,
                                                      false,
                                                      mutated);
    Results[resultBase + LUDUS_MH_PARITY_MUTATION_WORD] = uint4(asuint(mutated), isMutationValid == true ? 0 : 1, 0, 0);
    Results[resultBase + LUDUS_MH_PARITY_EMISSION_WORD] =
        uint4(asuint(aovs.Emission), aovQueries.HasFailed == true ? 1 : 0);
    Results[resultBase + LUDUS_MH_PARITY_DIRECT_WORD] = uint4(asuint(aovs.Direct), 0);
    Results[resultBase + LUDUS_MH_PARITY_INDIRECT_WORD] = uint4(asuint(aovs.Indirect), 0);
    launch.SampleIndex = LUDUS_MH_PARITY_ITERATIONS;
    RayQueryContext failedQueries = (RayQueryContext)0;
    AdvanceMetropolisChain(Chains, Films, scene, launch, failedQueries, MH_RAO_BLACKWELL, isJumpRestore);
    uint lifecycleFailures = failedQueries.HasFailed == true &&
                                     all(Chains[chainBase + MH_IDENTITY_WORD] == previousIdentity) == true &&
                                     all(Films[filmBase] == previousFilm) == true
                                 ? 0
                                 : 1;
    // Force a real restoration with a known unfinished RB state. The restoration
    // must flush H/c, reset H/P, and replace the state without an MH acceptance test.
    if (isJumpRestore == true)
    {
        JumpRestoreRates rates;
        TryComputeJumpRestoreRates(2, JR_RESTORATION_SCALE, rates);
        static const uint MAXIMUM_RESTORE_TICKETS = 128;
        uint ticket = 0;
        [loop] for (; ticket < MAXIMUM_RESTORE_TICKETS; ++ticket)
        {
            launch.SampleIndex = LUDUS_MH_PARITY_ITERATIONS + ticket;
            if (SampleMetropolisRandom(launch, JR_PROPOSAL_SCOPE, MH_LARGE_STEP_DIMENSION) < rates.RestoreProbability)
                break;
        }
        Chains[chainBase + MH_CURRENT_WORD] = asuint(float4(1, 1, 1, 2));
        Chains[chainBase + MH_TOUR_WORD] = uint4(asuint(0.25f), asuint(1.75f), MH_BURN_IN, 0);
        Chains[chainBase + MH_IDENTITY_WORD] = uint4(launch.Seed, MH_RECORD_VERSION, launch.SampleIndex);
        [unroll] for (uint word = 0; word < LUDUS_MH_FILM_WORDS; ++word) Films[filmBase + word] = uint4(0);
        RayQueryContext restoreQueries = (RayQueryContext)0;
        restoreQueries.MaximumSurfaceQueries = 8;
        AdvanceMetropolisChain(Chains, Films, scene, launch, restoreQueries, MH_RAO_BLACKWELL, true);
        float4 restoredFilm = asfloat(Films[filmBase + MH_RAO_BLACKWELL * LUDUS_MH_ACCUMULATOR_WORDS]);
        float4 restoredTour = asfloat(Chains[chainBase + MH_TOUR_WORD]);
        lifecycleFailures += ticket == MAXIMUM_RESTORE_TICKETS || restoreQueries.HasFailed == true ||
                                     abs(restoredFilm.w - 1.75f * rates.MeanHoldingTime / 2) > 0.000001f ||
                                     restoredTour.x != 1 || restoredTour.y != 1
                                 ? 1
                                 : 0;
    }
    // Even pixels model a camera reset with an unchanged scene/seed; odd pixels a World replacement.
    scene.Generation.x += pixel % 2;
    launch.SampleIndex = 0;
    RayQueryContext resetQueries = (RayQueryContext)0;
    resetQueries.MaximumSurfaceQueries = 8;
    float3 resetRadiance =
        AdvanceMetropolisChain(Chains, Films, scene, launch, resetQueries, MH_RAO_BLACKWELL, isJumpRestore);
    lifecycleFailures += resetQueries.HasFailed == true ? 1 : 0;
    // Exercise the same primitives on exact inputs, independently of transport rounding.
    MetropolisTour tour;
    tour.RejectionProduct = 1;
    tour.HoldingWeight = 1;
    TryAdvanceMetropolisTour(0.5f, tour);
    TryAdvanceMetropolisTour(0.5f, tour);
    Results[pixel * LUDUS_MH_PARITY_RESULT_WORDS + MH_ESTIMATOR_COUNT] =
        uint4(asuint(tour.RejectionProduct), asuint(tour.HoldingWeight), lifecycleFailures, asuint(resetRadiance.x));
}
