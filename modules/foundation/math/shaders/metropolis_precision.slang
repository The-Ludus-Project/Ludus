#pragma once

// LUSL does not yet express precise. Keep the intermediate rounding of the compensated addition.
void AccumulateMetropolisRadiance(float3 radiance,
                                  float weight,
                                  float4 sum,
                                  float4 compensation,
                                  out float4 outContribution,
                                  out float4 outCombined,
                                  out float4 outCompensation)
{
    precise float4 contribution = float4(radiance * weight, weight);
    precise float4 adjusted = contribution - compensation;
    precise float4 combined = sum + adjusted;
    precise float4 residual = (combined - sum) - adjusted;
    outContribution = contribution;
    outCombined = combined;
    outCompensation = residual;
}
