#include "hit_record.slang"
#include "line_sampling.slang"

// Passes 2 and 3 (scene compute): rebuild the recorded surface and estimate first-hit direct
// lighting with one line sample in direction U (line_sampling.slang):
// - ShadeLineSampling: emission plus the line estimate. The graph's color output.
// - ShadeVisibleFraction: the visible fraction L_visible / c of the same chord, as gray, or zero for a
//   non-mesh light (visibleFraction output). Accumulated, it is the mean visible fraction, not
//   radiance: 1 where the selected emitters are unoccluded and 0 in umbra.
// Both passes read the same random dimensions, so they build the same chord for every sample.
// A primary miss returns the environment from ShadeLineSampling and zero from ShadeVisibleFraction.
// There is no indirect bounce. At most one line and one visibility query; the camera ray is not
// traced again, because the surface comes from the record.

struct ShadingPoint
{
    SurfaceHit Hit;
    MaterialSample Material;
    float3 ShadingNormalWorld;
    float3 ViewDirectionWorld;
    float3 Throughput; ///< Smooth-glass chain weight from the camera to Hit.
    float3 Radiance;   ///< Environment of a camera miss, or what the smooth-glass chain collected.
};

/// Rebuild this pixel's recorded surface, following smooth glass to the first surface a line sample can
/// light (FollowSpecularChain, up to SCENE_SPECULAR_CHAIN_EVENTS surface queries). Returns false when the
/// pixel needs no strategy: a miss (outIsMiss is set; outPoint.Radiance holds what the camera path
/// reached) or a failure (queries.HasFailed is set).
bool TryLoadShadingPoint(RWStructuredBuffer<uint4> inputWords,
                         SceneContext scene,
                         RayLaunch launch,
                         inout RayQueryContext queries,
                         out ShadingPoint outPoint,
                         out bool outIsMiss)
{
    outPoint = (ShadingPoint)0;
    outIsMiss = false;
    const SceneQuery recordStatus = LoadPrimaryHitSurface(inputWords, scene, launch, queries, outPoint.Hit);
    if (recordStatus == SceneQuery::Failure)
        return false;
    // The primary pass traced this exact ray: same launch, camera and stored jitter.
    Ray cameraRay = outPoint.Hit.IncomingRay;
    outPoint.ViewDirectionWorld = -cameraRay.DirectionWorld;
    if (recordStatus == SceneQuery::Miss)
    {
        outPoint.Radiance = EvaluateEnvironment(scene, cameraRay.DirectionWorld);
        outIsMiss = true;
        return false;
    }
    SpecularChain chain =
        FollowSpecularChain(scene, launch, queries, outPoint.Hit, SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST);
    outPoint.Radiance = chain.Radiance;
    if (chain.IsSurface == false)
    {
        outIsMiss = queries.HasFailed == false;
        return false;
    }
    outPoint.Hit = chain.Hit;
    outPoint.Throughput = chain.Throughput;
    outPoint.ViewDirectionWorld = chain.ViewDirectionWorld;
    outPoint.Material = EvaluateMaterial(scene, outPoint.Hit);
    float normalLengthSquared = dot(outPoint.Material.ShadingNormalWorld, outPoint.Material.ShadingNormalWorld);
    if (outPoint.Material.IsValid == false || normalLengthSquared <= 0)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return false;
    }
    outPoint.ShadingNormalWorld = outPoint.Material.ShadingNormalWorld * rsqrt(normalLengthSquared);
    return true;
}

/// Emission plus one line sample in direction U.
float3 ShadeLineSampling(SceneContext scene,
                         RayLaunch launch,
                         inout RayQueryContext queries,
                         ShadeLineSamplingResources resources)
{
    ShadingPoint shadingPoint;
    bool isMiss;
    if (TryLoadShadingPoint(resources.Hits.Words, scene, launch, queries, shadingPoint, isMiss) == false)
        return isMiss == true ? shadingPoint.Radiance : float3(0);
    float3 radiance = EvaluateEmission(scene, shadingPoint.Hit, shadingPoint.ViewDirectionWorld);
    EmitterLineProposal proposal;
    if (ProposeLineU(scene,
                     launch,
                     shadingPoint.Hit,
                     shadingPoint.ShadingNormalWorld,
                     true,
                     SHADE_LINE_U_DIMENSION_FIRST,
                     SHADE_LINE_U_POSITION_DIMENSION,
                     queries,
                     proposal) == true)
        radiance += EstimateLineProposal(scene,
                                         launch,
                                         shadingPoint.Hit,
                                         shadingPoint.Material,
                                         shadingPoint.ShadingNormalWorld,
                                         shadingPoint.ViewDirectionWorld,
                                         proposal,
                                         queries);
    return ValidateSceneRadiance(shadingPoint.Radiance + shadingPoint.Throughput * radiance, queries);
}

/// The visible fraction L_visible / c of the U chord that ShadeLineSampling builds, as gray.
float3 ShadeVisibleFraction(SceneContext scene,
                            RayLaunch launch,
                            inout RayQueryContext queries,
                            ShadeVisibleFractionResources resources)
{
    ShadingPoint shadingPoint;
    bool isMiss;
    if (TryLoadShadingPoint(resources.Hits.Words, scene, launch, queries, shadingPoint, isMiss) == false)
        return float3(0);
    EmitterLineProposal proposal;
    ProposeLineU(scene,
                 launch,
                 shadingPoint.Hit,
                 shadingPoint.ShadingNormalWorld,
                 false,
                 SHADE_LINE_U_DIMENSION_FIRST,
                 SHADE_LINE_U_POSITION_DIMENSION,
                 queries,
                 proposal);
    return ValidateSceneRadiance(float3(GetVisibleChordFraction(proposal)), queries);
}
