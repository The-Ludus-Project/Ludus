#include "caustic_evaluation.slang"

enum FgRadianceComponent : uint
{
    Combined = 0,
    Direct = 1,
    FinalGather = 2,
    VisibleCaustics = 3,
    GlossyCameraCaustics = 4,
};

// Raw linear radiance: current emission/direct lighting, the resampled final gather
// and the separately resampled backprojected caustics. Accumulate and ToneMap are
// ordinary editable graph nodes; no denoiser is used to establish correctness.
float3
ShadeGuidedFg(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, ShadeGuidedFgResources resources)
{
    if (HasFgCausticCapacity(resources.CausticHistory.Words, launch) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
        return float3(0);
    }
    FgPathReservoir reservoir =
        LoadFgPath(resources.SpatialPaths.Words, resources.CausticHistory.Words, false, GetFgPixel(launch));
    if (IsCurrentFgPath(reservoir, scene, launch, queries) == false)
        return float3(0);
    FgCausticReservoir caustic =
        LoadFgCaustic(resources.SpatialPaths.Words, resources.CausticHistory.Words, launch, false);
    if (caustic.Version != FG_VERSION)
    {
        FailSceneQuery(queries, caustic.Confidence);
        return float3(0);
    }
    float3 emission;
    uint4 key = uint4(launch.Seed, launch.SampleIndex, GetFgPixel(launch));
    FgPoint receiver = TraceFgCamera(scene, launch, key, queries, emission);
    float3 direct = emission;
    if (receiver.IsValid == true)
        direct += EstimateFgDirect(scene, launch, receiver, queries);
    FgPoint reservoirReceiver = LoadFgReceiver(scene, reservoir, queries);
    float3 indirect = EvaluateFgPath(scene, reservoir, reservoirReceiver, false, queries) * reservoir.Weight;
    float3 causticRadiance = EvaluateFgCaustic(scene, launch, caustic.Photon, queries) * caustic.Weight;
    float3 radiance = direct + indirect + causticRadiance;
    if (all(isfinite(radiance)) == false || any(radiance < 0) == true)
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
    switch (FgRadianceComponent(FG_RADIANCE_COMPONENT))
    {
        case FgRadianceComponent::Direct:
            return direct;
        case FgRadianceComponent::FinalGather:
            return indirect;
        case FgRadianceComponent::VisibleCaustics:
            return causticRadiance;
        case FgRadianceComponent::GlossyCameraCaustics:
            return (reservoir.Flags & FG_RADIANCE_FLAG) != 0 ? indirect : float3(0);
        default:
            return radiance;
    }
}
