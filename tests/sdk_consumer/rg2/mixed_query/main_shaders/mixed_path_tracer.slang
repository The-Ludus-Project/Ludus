#include "mixed_path_record.slang"
#include "mixed_query_cases.h"

// A path tracer with next-event estimation and BSDF continuation over scene query interface v2. It names no geometric
// representation: the package's scene_query_providers decide what the queries see, and this source stays the same for a
// triangle BVH, a full scan, analytic spheres and planes, and any provider order.
//
// Direct light combines the light sample and the continuation with the balance heuristic. Thanks to Eric Veach and
// Leonidas J. Guibas, "Optimally Combining Sampling Techniques for Monte Carlo Rendering", SIGGRAPH 1995,
// https://doi.org/10.1145/218380.218498, section 3.2.
float3 TraceMixedPaths(SceneContext scene,
                       RayLaunch invocation,
                       inout RayQueryContext queries,
                       TraceMixedPathsResources resources)
{
    const uint item = invocation.WorkItemIndex;
    if (item >= MIXED_PATH_COUNT || item >= resources.Paths.GetCount())
        return float3(0);
    // Address the random stream by path, as an image dispatch does by pixel.
    RayLaunch launch = invocation;
    launch.PositionPixel = uint2(item % MIXED_PATH_GRID_X, item / MIXED_PATH_GRID_X);
    launch.ExtentPixel = uint2(MIXED_PATH_GRID_X, MIXED_PATH_GRID_Y);
    const float2 positionPixel =
        float2(launch.PositionPixel) + float2(SampleUniformFloat01(launch, 0), SampleUniformFloat01(launch, 1));
    const float2 positionScreen = positionPixel / float2(launch.ExtentPixel) * 2 - 1;
    Ray ray;
    ray.OriginWorld = float3(0, MIXED_PATH_CAMERA_Y, MIXED_PATH_CAMERA_Z);
    ray.DirectionWorld =
        normalize(float3(positionScreen.x * MIXED_PATH_HALF_WIDTH, 1, -positionScreen.y * MIXED_PATH_HALF_HEIGHT));
    ray.MinDistanceWorld = 0;
    ray.MaxDistanceWorld = MIXED_PATH_MAXIMUM_DISTANCE;

    MixedPathRecord result = (MixedPathRecord)0;
    float3 radiance = float3(0);
    float3 direct = float3(0);
    float3 throughput = float3(1);
    float3 previousPositionWorld = ray.OriginWorld;
    float continuationPdf = 0;
    uint vertexCount = 0;
    uint lightCount = 0;
    for (uint vertex = 0; vertex < MIXED_PATH_VERTICES && queries.HasFailed == false; ++vertex)
    {
        SceneInteraction hit;
        const SceneQuery status = TraceClosestInteraction(scene, queries, ray, hit);
        if (status == SceneQuery::Failure)
            break;
        // Emission the continuation found, weighted against the light sample taken at the previous vertex.
        const RayLightEvaluation found = EvaluateInteractionLightAlongRay(scene,
                                                                          queries,
                                                                          previousPositionWorld,
                                                                          ray.DirectionWorld,
                                                                          status,
                                                                          hit,
                                                                          LightSelectionPolicy::Uniform);
        const float foundPdf = found.SelectionPmf * found.ConditionalPdfSolidAngle;
        radiance += throughput * found.Radiance * (vertex == 0 ? 1 : continuationPdf / (continuationPdf + foundPdf));
        if (status == SceneQuery::Miss)
            break;
        result.Vertices[vertex] = (uint(hit.Primitive.Kind) << MIXED_PATH_KIND_SHIFT) | hit.Primitive.PrimitiveIndex;
        vertexCount += 1;
        MaterialSample material = EvaluateInteractionMaterial(scene, queries, hit);
        if (material.IsValid == false)
            break;
        const float3 viewDirectionWorld = -ray.DirectionWorld;
        // Shade the side the path arrived on.
        if (dot(material.ShadingNormalWorld, viewDirectionWorld) < 0)
            material.ShadingNormalWorld = -material.ShadingNormalWorld;

        const uint firstDimension = MIXED_PATH_CAMERA_DIMENSIONS + vertex * MIXED_PATH_VERTEX_DIMENSIONS;
        const SceneLightSample light = SampleLight(scene,
                                                   hit.PositionWorld,
                                                   launch,
                                                   firstDimension,
                                                   firstDimension + MIXED_PATH_LIGHT_SHAPE_OFFSET,
                                                   LightSelectionPolicy::Uniform,
                                                   queries);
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
                TestInteractionVisibility(scene, queries, hit, light.Incident, MakeScenePrimitiveExclusions()) ==
                    SceneQuery::Miss)
            {
                direct += throughput * value * light.Incident.IncidentCoefficient * (cosine * weight / lightPdf);
                lightCount += 1;
            }
        }

        const uint continuation = firstDimension + MIXED_PATH_CONTINUATION_OFFSET;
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
        ray = SpawnInteractionRay(scene, queries, hit, directionWorld, MIXED_PATH_MAXIMUM_DISTANCE);
    }
    result.RadianceAndCount = float4(radiance + direct, float(vertexCount));
    result.DirectLight = float4(direct, float(lightCount));
    result.Stream = uint4(launch.Seed,
                          launch.SampleIndex,
                          queries.HasFailed == true ? queries.FailureReason : MIXED_QUERY_NO_FAILURE);
    resources.Paths.Store(item, result);
    return float3(0);
}
