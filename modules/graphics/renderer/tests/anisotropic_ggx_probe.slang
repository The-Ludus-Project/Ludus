#include "material_scattering.slang"
#include "raster_bindings.slang"

static const uint WORDS_PER_PROBE = 3;
static const uint LIGHT_WORD = 1;
static const uint WIDTHS_AND_RESULT_WORD = 2;
static const uint PROPOSAL_SAMPLES_PER_SIDE = 128;
static const uint PROPOSAL_MODE_DISK_WARP = 1;
static const uint PROPOSAL_MODE_SPHERICAL_CAP = 2;
LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Probes;

[shader("compute")][numthreads(1, 1, 1)] void ComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint baseWord = dispatchThreadId.x * WORDS_PER_PROBE;
    float3 viewTangent = Probes[baseWord].xyz;
    float3 lightTangent = Probes[baseWord + LIGHT_WORD].xyz;
    float4 widthsAndResult = Probes[baseWord + WIDTHS_AND_RESULT_WORD];
    uint proposalMode = uint(lightTangent.z + 0.5);
    if (lightTangent.x == 0 && lightTangent.y == 0 &&
        (proposalMode == PROPOSAL_MODE_DISK_WARP || proposalMode == PROPOSAL_MODE_SPHERICAL_CAP))
    {
        float3 normalWorld = float3(0, 0, 1);
        float4 tangentWorld = float4(1, 0, 0, 1);
        uint accepted = 0;
        for (uint row = 0; row < PROPOSAL_SAMPLES_PER_SIDE; ++row)
        {
            float first = (float(row) + 0.5) / float(PROPOSAL_SAMPLES_PER_SIDE);
            float radius = sqrt(first);
            for (uint column = 0; column < PROPOSAL_SAMPLES_PER_SIDE; ++column)
            {
                float second = (float(column) + 0.5) / float(PROPOSAL_SAMPLES_PER_SIDE);
                float3 reflectedWorld;
                if (proposalMode == PROPOSAL_MODE_SPHERICAL_CAP)
                {
                    reflectedWorld = SampleDirectionalGgxSphericalCapReflection(widthsAndResult.xy,
                                                                                normalWorld,
                                                                                tangentWorld,
                                                                                0,
                                                                                viewTangent,
                                                                                float2(first, second));
                }
                else
                {
                    float2 disk = ComputeUnitAzimuth(second) * radius;
                    reflectedWorld = SampleDirectionalGgxReflection(widthsAndResult.xy,
                                                                    normalWorld,
                                                                    tangentWorld,
                                                                    0,
                                                                    viewTangent,
                                                                    disk);
                }
                if (dot(normalWorld, reflectedWorld) > 0)
                {
                    ++accepted;
                }
            }
        }
        widthsAndResult.z = float(accepted) / float(PROPOSAL_SAMPLES_PER_SIDE * PROPOSAL_SAMPLES_PER_SIDE);
        Probes[baseWord + WIDTHS_AND_RESULT_WORD] = widthsAndResult;
        return;
    }
    float2 azimuth = ComputeUnitAzimuth(widthsAndResult.w);
    Probes[baseWord].w = azimuth.x;
    Probes[baseWord + LIGHT_WORD].w = azimuth.y;
    float3 halfTangent = NormalizeOrZero(viewTangent + lightTangent);
    widthsAndResult.z = ComputeDirectionalGgx(widthsAndResult.xy, viewTangent, lightTangent, halfTangent).z;
    Probes[baseWord + WIDTHS_AND_RESULT_WORD] = widthsAndResult;
}
