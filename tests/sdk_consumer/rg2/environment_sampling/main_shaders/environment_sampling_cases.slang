#include "environment_sampling_cases.h"
#include "environment_sampling_record.slang"

// Environment importance sampling fixture: draws the scene's only light, its environment, through the public scene
// interface and evaluates the matching density, for comparison with the CPU distribution (environment.cpp).

float ComputeProbePosition(uint position)
{
    return position == 0 ? ENVIRONMENT_SAMPLING_EDGE_FRACTION
                         : (position == 1 ? 0.5 : 1 - ENVIRONMENT_SAMPLING_EDGE_FRACTION);
}
float3 ComputeProbeDirection(uint index)
{
    const uint2 extentTexel = uint2(ENVIRONMENT_SAMPLING_GRID_WIDTH, ENVIRONMENT_SAMPLING_GRID_HEIGHT);
    const uint texel = index % (extentTexel.x * extentTexel.y);
    const uint position = index / (extentTexel.x * extentTexel.y);
    const float2 offsetTexel = float2(ComputeProbePosition(position % ENVIRONMENT_SAMPLING_POSITIONS_PER_AXIS),
                                      ComputeProbePosition((position / ENVIRONMENT_SAMPLING_POSITIONS_PER_AXIS) %
                                                           ENVIRONMENT_SAMPLING_POSITIONS_PER_AXIS));
    const float2 coordinates =
        (float2(texel % extentTexel.x, texel / extentTexel.x) + offsetTexel) / float2(extentTexel);
    const float longitude = 2 * PI * coordinates.x;
    const float theta = PI * coordinates.y;
    return float3(sin(theta) * cos(longitude), cos(theta), sin(theta) * sin(longitude));
}

float3 RunEnvironmentSamplingCases(SceneContext scene,
                                   RayLaunch launch,
                                   inout RayQueryContext queries,
                                   RunEnvironmentSamplingCasesResources resources)
{
    const uint index = launch.WorkItemIndex;
    if (index >= ENVIRONMENT_SAMPLING_CASE_COUNT || index >= resources.Records.GetCount())
        return float3(0);
    const float3 receiverWorld = float3(0);
    SceneLightSample light = SampleLight(scene, receiverWorld, LightSelectionPolicy::Uniform, queries);
    const float3 probeWorld = ComputeProbeDirection(index);
    RayLightEvaluation missed = EvaluateLightAlongRay(scene,
                                                      receiverWorld,
                                                      probeWorld,
                                                      SceneQuery::Miss,
                                                      (SurfaceHit)0,
                                                      LightSelectionPolicy::Uniform);
    EnvironmentSamplingRecord record;
    record.Drawn = float4(light.Incident.DirectionWorld, light.Incident.ConditionalProbability);
    record.Incident = float4(light.Incident.IncidentCoefficient,
                             EvaluateIncidentEnvironmentPdfSolidAngle(scene, light.Incident.DirectionWorld));
    record.Probe = float4(probeWorld, EvaluateIncidentEnvironmentPdfSolidAngle(scene, probeWorld));
    record.State = uint4(light.Incident.HasSample == true ? 1 : 0,
                         queries.HasFailed == true ? 1 : 0,
                         asuint(missed.ConditionalPdfSolidAngle),
                         asuint(missed.Radiance.y));
    resources.Records.Store(index, record);
    return float3(0);
}

// The camera pass only shows that every case has a sample.
float3 ShowEnvironmentSamplingCases(SceneContext scene,
                                    RayLaunch launch,
                                    inout RayQueryContext queries,
                                    ShowEnvironmentSamplingCasesResources resources)
{
    const uint index = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    const EnvironmentSamplingRecord record = resources.Records.Load(index % ENVIRONMENT_SAMPLING_CASE_COUNT);
    return record.State.x == 1 && record.State.y == 0 ? float3(0, 1, 0) : float3(1, 0, 0);
}
