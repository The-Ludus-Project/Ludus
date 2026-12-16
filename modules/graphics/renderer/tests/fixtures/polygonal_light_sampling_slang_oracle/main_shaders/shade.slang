#include "hit_record.slang"
#include "polygonal_light.slang"

// Passes 1 to 4 (scene compute): first-hit direct lighting from every scene light, one output per
// estimator of Christoph Peters, "BRDF Importance Sampling for Polygonal Lights", ACM Transactions on Graphics 40(4),
// Article 140, 2021, https://doi.org/10.1145/3450626.3459672 (polygonal_light.slang names the sections):
// - ShadeClampedOptimalMis: one projected solid angle and one LTC sample per triangle, combined with section 4.3's
//   clamped optimal MIS; v is the PROJECTED_SOLID_ANGLE_MIS_VISIBILITY Graph setting (main.lushader.json). The graph's
//   color output. This pass also traces the camera ray and records the hit for the other three.
// - ShadeBalanceHeuristic: the same two samples with Veach's balance heuristic (Peters' Fig. 10b).
// - ShadeProjectedSolidAngle: the projected solid angle sample alone (sections 3 and 6.2).
// - ShadeLtc: the LTC sample alone (section 4.1). The LTC can be zero where the BRDF is not, so this output estimates
//   the shading only within the LTC's support; it is not an unbiased image of the scene.
// As in Peters' renderer (section 6.1), every light is shaded, shadows come from one shadow ray per sample, the
// estimate is direct lighting only, and the shading normal is clipped to the hemisphere of the view direction. Every
// pass returns the surface's own emission plus the sum over lights; a primary miss returns the environment.
// Analytic lights and the environment use the default incident-light proposal in every output. The emission
// at the sampled point (including emission maps and sidedness) and its occlusion come from the scene; light samples do
// not apply the emitter's alpha cutoff, as in the other templates. Each triangle costs up to two visibility queries in
// the MIS passes and one in the single-technique passes. The linked budget reserves the MIS cost and one shadow
// query per other source for every pass (hit_record.slang).

// Thanks to the Slang authors, core module noinline attribute reference:
// https://docs.shader-slang.org/en/latest/external/core-module-reference/attributes/noinline.html
// TryLoadShadingPoint, ShadeSceneLights and SamplePolygonalLightTechnique take the estimator as an argument and
// are not inlined, so the four passes share one copy of the per-triangle code; four specialized copies would exceed
// the package's generated Metal source limit. ShadeEstimator passes them a local copy of queries: SPIR-V logical
// addressing admits no forwarded pointer, so Slang may still inline a helper whose inout argument is forwarded.

struct ShadingPoint
{
    SurfaceHit Hit;
    MaterialSample Material;
    float3 ViewDirectionWorld;
    PolygonalLightReceiver Receiver;
    float3 Throughput; ///< Smooth-glass chain weight from the camera to Hit.
};

/// Rebuild this pixel's recorded surface, after tracing and recording it when isPrimary. Returns false when the pixel
/// needs no light: a primary miss (outRadiance is the environment) or a failure (queries.HasFailed is set, outRadiance
/// is 0). On success outRadiance is the surface's emission.
[noinline] bool TryLoadShadingPoint(RWStructuredBuffer<uint4> inputWords,
                                    SceneContext scene,
                                    RayLaunch launch,
                                    bool isPrimary,
                                    inout RayQueryContext queries,
                                    out ShadingPoint outPoint,
                                    out float3 outRadiance)
{
    outPoint = (ShadingPoint)0;
    outRadiance = float3(0);
    // A failed primary query is recorded too, so every comparison pass shows the error color for this sample.
    if (isPrimary == true &&
        TraceAndStorePrimaryHit(inputWords, scene, launch, queries, PRIMARY_RANDOM_DIMENSION_FIRST) ==
            SceneQuery::Failure)
        return false;
    // The first pass traced this exact ray: same launch, camera and stored jitter.
    const SceneQuery recordStatus = LoadPrimaryHitSurface(inputWords, scene, launch, queries, outPoint.Hit);
    if (recordStatus == SceneQuery::Failure)
        return false;
    if (recordStatus == SceneQuery::Miss)
    {
        outRadiance = EvaluateEnvironment(scene, outPoint.Hit.IncomingRay.DirectionWorld);
        return false;
    }
    // Smooth glass is followed to the first surface the estimators can shade (FollowSpecularChain, up to
    // SCENE_SPECULAR_CHAIN_EVENTS surface queries); every pass draws the same chain.
    SpecularChain chain =
        FollowSpecularChain(scene, launch, queries, outPoint.Hit, SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST);
    outRadiance = chain.Radiance;
    if (chain.IsSurface == false)
        return false;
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
    outPoint.Material.ShadingNormalWorld *= rsqrt(normalLengthSquared);
    // Peters 2021, section 6.1: the BSDF and both techniques use the shading normal clipped to the view's hemisphere.
    // Only a front face is clipped: a one-sided surface seen from behind keeps a zero BSDF, as in the other templates,
    // because a normal clipped towards the viewer would light it from the far side of the surface.
    if (outPoint.Hit.IsFrontFace == true)
        outPoint.Material.ShadingNormalWorld =
            ClipShadingNormalToOutgoingHemisphere(outPoint.Material.ShadingNormalWorld, outPoint.ViewDirectionWorld);
    outPoint.Receiver = MakePolygonalLightReceiver(outPoint.Hit.PositionWorld,
                                                   outPoint.Material.ShadingNormalWorld,
                                                   outPoint.ViewDirectionWorld,
                                                   outPoint.Material.BaseColor,
                                                   outPoint.Material.Metallic,
                                                   outPoint.Material.Roughness);
    outRadiance += outPoint.Throughput * EvaluateEmission(scene, outPoint.Hit, outPoint.ViewDirectionWorld);
    return true;
}

/// One sample of one technique of a prepared triangle, with its emission and shadow ray; zero when the technique
/// cannot sample, the estimator gives the sample no weight or the sample is occluded.
[noinline] float3 SamplePolygonalLightTechnique(SceneContext scene,
                                                ShadingPoint shadingPoint,
                                                TriangleData triangle,
                                                PolygonalLight light,
                                                uint estimator,
                                                uint technique,
                                                float2 randomSample,
                                                inout RayQueryContext queries)
{
    PolygonalLightSample lightSample;
    if (UsesPolygonalLightTechnique(estimator, technique) == false ||
        TrySamplePolygonalLight(shadingPoint.Receiver, light, technique, randomSample, lightSample) == false)
        return float3(0);
    float3 throughput = EstimatePolygonalLightSample(estimator,
                                                     technique,
                                                     shadingPoint.Material,
                                                     shadingPoint.ViewDirectionWorld,
                                                     light,
                                                     lightSample,
                                                     PROJECTED_SOLID_ANGLE_MIS_VISIBILITY);
    if (any(throughput > 0) == false)
        return float3(0);
    SurfaceHit emitterHit = GetSurfaceHit(scene, triangle.TriangleIndex, lightSample.Barycentric);
    if (emitterHit.IsValid == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return float3(0);
    }
    float3 emission = EvaluateEmission(scene, emitterHit, -lightSample.DirectionWorld);
    if (any(emission > 0) == false)
        return float3(0);
    IncidentLightSample shadowRay = (IncidentLightSample)0;
    shadowRay.TriangleIndex = triangle.TriangleIndex;
    shadowRay.Barycentric = lightSample.Barycentric;
    shadowRay.PositionWorld = emitterHit.PositionWorld;
    shadowRay.DirectionWorld = lightSample.DirectionWorld;
    shadowRay.DistanceWorld = lightSample.DistanceWorld;
    shadowRay.HasFiniteEndpoint = true;
    shadowRay.HasSample = true;
    // An occluded or failed query adds nothing; a failure has latched queries.HasFailed.
    if (TestVisibility(scene, queries, shadingPoint.Hit, shadowRay) != SceneQuery::Miss)
        return float3(0);
    return throughput * emission;
}

/// One conditional sample for a non-mesh source. All four outputs share this estimate.
float3 SampleNonMeshLight(SceneContext scene,
                          RayLaunch launch,
                          ShadingPoint shadingPoint,
                          uint sourceIndex,
                          uint dimension,
                          inout RayQueryContext queries)
{
    IncidentLightSample light = SampleIncidentLight(scene, sourceIndex, shadingPoint.Hit, launch, dimension, queries);
    if (light.HasSample == false || light.ConditionalProbability <= 0 || any(light.IncidentCoefficient > 0) == false)
        return float3(0);
    float cosine =
        ComputeStandardBsdfCosine(shadingPoint.Material, shadingPoint.ViewDirectionWorld, light.DirectionWorld);
    if (cosine <= 0)
        return float3(0);
    float3 value;
    float density;
    EvaluateStandardBsdf(shadingPoint.Material, shadingPoint.ViewDirectionWorld, light.DirectionWorld, value, density);
    if (any(value > 0) == false || TestVisibility(scene, queries, shadingPoint.Hit, light) != SceneQuery::Miss)
        return float3(0);
    return value * light.IncidentCoefficient * (cosine / light.ConditionalProbability);
}

/// Sum one estimate per source. Mesh lights use the polygonal techniques on each triangle;
/// other kinds use the scene's incident-light sampler. Reserve the worst-case budget for all outputs.
[noinline] float3 ShadeSceneLights(SceneContext scene,
                                   RayLaunch launch,
                                   ShadingPoint shadingPoint,
                                   uint estimator,
                                   inout RayQueryContext queries)
{
    uint sourceCount = GetLightCount(scene);
    // Each source needs at least one slot and one visibility query; bound the counting pass too.
    if (sourceCount > MAX_LIGHT_SAMPLE_SLOTS || sourceCount > queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return float3(0);
    }
    uint triangleCount = 0;
    uint otherCount = 0;
    for (uint sourceIndex = 0; sourceIndex < sourceCount; ++sourceIndex)
    {
        LightInfo source = GetLightInfo(scene, sourceIndex);
        if (source.Kind == SceneLightKind::Mesh)
            triangleCount += uint(GetEmitter(scene, source.EmitterIndex).y);
        else
            ++otherCount;
    }
    if (triangleCount + otherCount > MAX_LIGHT_SAMPLE_SLOTS ||
        triangleCount * SHADOW_QUERIES_PER_MIS_LIGHT + otherCount > queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return float3(0);
    }
    float3 radiance = float3(0);
    uint triangleSlot = 0;
    // Keep triangle dimensions stable when a non-mesh light is added.
    uint otherSlot = triangleCount;
    for (uint sourceIndex = 0; sourceIndex < sourceCount; ++sourceIndex)
    {
        LightInfo source = GetLightInfo(scene, sourceIndex);
        if (source.Kind != SceneLightKind::Mesh)
        {
            uint dimension = POLYGONAL_LIGHT_DIMENSION_FIRST + otherSlot * POLYGONAL_LIGHT_DIMENSIONS_PER_LIGHT;
            radiance += SampleNonMeshLight(scene, launch, shadingPoint, sourceIndex, dimension, queries);
            ++otherSlot;
            continue;
        }
        uint emitter = source.EmitterIndex;
        uint primitiveCount = uint(GetEmitter(scene, emitter).y);
        for (uint primitive = 0; primitive < primitiveCount; ++primitive, ++triangleSlot)
        {
            TriangleData triangle = GetEmitterTriangle(scene, emitter, primitive);
            MaterialSample emitterMaterial = GetMaterial(scene, triangle.MaterialIndex);
            PolygonalLight polygonalLight;
            if (triangle.IsValid == false || emitterMaterial.IsValid == false ||
                TryPreparePolygonalLight(shadingPoint.Receiver,
                                         triangle.Position0World,
                                         triangle.Position1World,
                                         triangle.Position2World,
                                         triangle.GeometricNormalWorld,
                                         emitterMaterial.Emission,
                                         emitterMaterial.IsEmissionTwoSided,
                                         polygonalLight) == false)
            {
                FailSceneQuery(queries, LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
                return float3(0);
            }
            // A triangle below the horizon or a one-sided emitter seen from behind needs no shadow ray.
            if (any(polygonalLight.DiffuseCoefficient > 0) == false)
                continue;
            uint dimension = POLYGONAL_LIGHT_DIMENSION_FIRST + triangleSlot * POLYGONAL_LIGHT_DIMENSIONS_PER_LIGHT;
            for (uint technique = 0; technique < POLYGONAL_LIGHT_TECHNIQUE_COUNT; ++technique)
            {
                uint sampleDimension = dimension + (technique == PROJECTED_SOLID_ANGLE_TECHNIQUE
                                                        ? PROJECTED_SOLID_ANGLE_SAMPLE_DIMENSION_OFFSET
                                                        : LTC_SAMPLE_DIMENSION_OFFSET);
                float2 randomSample = float2(SampleUniformFloat01(launch, sampleDimension),
                                             SampleUniformFloat01(launch, sampleDimension + 1));
                radiance += SamplePolygonalLightTechnique(scene,
                                                          shadingPoint,
                                                          triangle,
                                                          polygonalLight,
                                                          estimator,
                                                          technique,
                                                          randomSample,
                                                          queries);
            }
        }
    }
    return radiance;
}

/// Emission plus the estimator's lighting; a nonfinite or negative estimate is a shader failure. Each pass works on a
/// copy of queries and writes it back, as the other templates' passes do.
float3 ShadeEstimator(RWStructuredBuffer<uint4> inputWords,
                      SceneContext scene,
                      RayLaunch launch,
                      uint estimator,
                      inout RayQueryContext queries)
{
    RayQueryContext passQueries = queries;
    ShadingPoint shadingPoint;
    float3 radiance;
    bool isPrimary = estimator == CLAMPED_OPTIMAL_MIS_ESTIMATOR;
    if (TryLoadShadingPoint(inputWords, scene, launch, isPrimary, passQueries, shadingPoint, radiance) == true)
    {
        radiance += shadingPoint.Throughput * ShadeSceneLights(scene, launch, shadingPoint, estimator, passQueries);
        if (IsFiniteBits(radiance) == false || any(radiance < 0) == true)
        {
            FailSceneQuery(passQueries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
            radiance = float3(0);
        }
    }
    queries = passQueries;
    return radiance;
}

float3 ShadeClampedOptimalMis(SceneContext scene,
                              RayLaunch launch,
                              inout RayQueryContext queries,
                              ShadeClampedOptimalMisResources resources)
{
    return ShadeEstimator(resources.Hits.Words, scene, launch, CLAMPED_OPTIMAL_MIS_ESTIMATOR, queries);
}

float3 ShadeBalanceHeuristic(SceneContext scene,
                             RayLaunch launch,
                             inout RayQueryContext queries,
                             ShadeBalanceHeuristicResources resources)
{
    return ShadeEstimator(resources.Hits.Words, scene, launch, BALANCE_HEURISTIC_ESTIMATOR, queries);
}

float3 ShadeProjectedSolidAngle(SceneContext scene,
                                RayLaunch launch,
                                inout RayQueryContext queries,
                                ShadeProjectedSolidAngleResources resources)
{
    return ShadeEstimator(resources.Hits.Words, scene, launch, PROJECTED_SOLID_ANGLE_ESTIMATOR, queries);
}

float3 ShadeLtc(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, ShadeLtcResources resources)
{
    return ShadeEstimator(resources.Hits.Words, scene, launch, LTC_ESTIMATOR, queries);
}
