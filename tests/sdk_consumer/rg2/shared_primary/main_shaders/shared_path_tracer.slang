#pragma once
#include "shared_primary_cases.h"
#include "shared_primary_record.slang"

// One authored path estimator shared verbatim by the RayOnly control and the Hybrid visibility route.
// Receives the already-resolved primary interaction (vertex 0) and runs emission, NEE with balance-heuristic MIS,
// and BSDF continuation for all vertices, using full transport visibility (including off-camera targets and blockers)
// at every bounce. No second direct-light estimate is added for raster first hits.
float3 RunSharedPathEstimator(SceneContext scene,
                              RayLaunch launch,
                              inout RayQueryContext inoutQueries,
                              Ray primaryRay,
                              SceneQuery primaryStatus,
                              SceneInteraction primaryHit,
                              out SharedPrimaryPathRecord outRecord)
{
    outRecord = (SharedPrimaryPathRecord)0;
    float3 radiance = float3(0);
    float3 direct = float3(0);
    float3 throughput = float3(1);
    float3 previousPositionWorld = primaryRay.OriginWorld;
    float continuationPdf = 0;
    uint vertexCount = 0;
    uint lightCount = 0;
    Ray ray = primaryRay;
    SceneQuery status = primaryStatus;
    SceneInteraction hit = primaryHit;

    outRecord.FirstHit =
        uint4(status == SceneQuery::Surface
                  ? ((uint(hit.Primitive.Kind) << SHARED_PRIMARY_KIND_SHIFT) | hit.Primitive.PrimitiveIndex)
                  : 0,
              status == SceneQuery::Surface ? hit.SourceId.x : 0,
              status == SceneQuery::Surface ? asuint(hit.DistanceWorld) : 0,
              uint(status));

    for (uint vertex = 0; vertex < SHARED_PRIMARY_VERTICES && inoutQueries.HasFailed == false; ++vertex)
    {
        if (vertex > 0)
        {
            status = TraceClosestInteraction(scene, inoutQueries, ray, hit);
            if (vertex == 1 && status == SceneQuery::Surface)
            {
                outRecord.Continuation.x =
                    (uint(hit.Primitive.Kind) << SHARED_PRIMARY_KIND_SHIFT) | hit.Primitive.PrimitiveIndex;
                outRecord.Continuation.y = asuint(hit.DistanceWorld);
            }
        }
        if (status == SceneQuery::Failure)
            break;

        const RayLightEvaluation found = EvaluateInteractionLightAlongRay(scene,
                                                                          inoutQueries,
                                                                          previousPositionWorld,
                                                                          ray.DirectionWorld,
                                                                          status,
                                                                          hit,
                                                                          LightSelectionPolicy::Uniform);
        const float foundPdf = found.SelectionPmf * found.ConditionalPdfSolidAngle;
        radiance += throughput * found.Radiance * (vertex == 0 ? 1 : continuationPdf / (continuationPdf + foundPdf));
        if (status == SceneQuery::Miss)
            break;

        vertexCount += 1;
        MaterialSample material = EvaluateInteractionMaterial(scene, inoutQueries, hit);
        if (material.IsValid == false)
            break;
        const float3 viewDirectionWorld = -ray.DirectionWorld;
        if (dot(material.ShadingNormalWorld, viewDirectionWorld) < 0)
            material.ShadingNormalWorld = -material.ShadingNormalWorld;

        const uint firstDimension = SHARED_PRIMARY_CAMERA_DIMENSIONS + vertex * SHARED_PRIMARY_VERTEX_DIMENSIONS;
        const SceneLightSample light = SampleLight(scene,
                                                   hit.PositionWorld,
                                                   launch,
                                                   firstDimension,
                                                   firstDimension + SHARED_PRIMARY_LIGHT_SHAPE_OFFSET,
                                                   LightSelectionPolicy::Uniform,
                                                   inoutQueries);
        const float cosine = dot(material.ShadingNormalWorld, light.Incident.DirectionWorld);
        if (light.Incident.HasSample == true && cosine > 0 && any(light.Incident.IncidentCoefficient > 0) == true)
        {
            float3 value;
            float bsdfPdf;
            EvaluateStandardBsdf(material, viewDirectionWorld, light.Incident.DirectionWorld, value, bsdfPdf);
            const float lightPdf = light.Selection.SelectionPmf * light.Incident.ConditionalProbability;
            const float weight =
                light.Incident.Measure == IncidentLightMeasure::Discrete ? 1 : lightPdf / (lightPdf + bsdfPdf);
            if (any(value > 0) == true &&
                TestInteractionVisibility(scene, inoutQueries, hit, light.Incident, MakeScenePrimitiveExclusions()) ==
                    SceneQuery::Miss)
            {
                direct += throughput * value * light.Incident.IncidentCoefficient * (cosine * weight / lightPdf);
                lightCount += 1;
            }
        }

        const uint continuation = firstDimension + SHARED_PRIMARY_CONTINUATION_OFFSET;
        const float3 samples = float3(SampleUniformFloat01(launch, continuation),
                                      SampleUniformFloat01(launch, continuation + 1),
                                      SampleUniformFloat01(launch, continuation + 2));
        const float3 directionWorld = SampleStandardBsdf(material, viewDirectionWorld, samples);
        float3 value;
        float pdf;
        EvaluateStandardBsdf(material, viewDirectionWorld, directionWorld, value, pdf);
        const float outgoingCosine = dot(material.ShadingNormalWorld, directionWorld);
        if ((pdf > 0) == false || (outgoingCosine > 0) == false)
            break;
        throughput *= value * (outgoingCosine / pdf);
        continuationPdf = pdf;
        previousPositionWorld = hit.PositionWorld;
        ray = SpawnInteractionRay(scene, inoutQueries, hit, directionWorld, SHARED_PRIMARY_MAXIMUM_DISTANCE);
    }

    const float3 total = radiance + direct;
    outRecord.RadianceAndCount = float4(total, float(vertexCount));
    outRecord.DirectLight = float4(direct, float(lightCount));
    outRecord.Continuation.z = launch.Seed.x;
    outRecord.Continuation.w = inoutQueries.HasFailed == true ? inoutQueries.FailureReason : SHARED_PRIMARY_NO_FAILURE;
    return total;
}
