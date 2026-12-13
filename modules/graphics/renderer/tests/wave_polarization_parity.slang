// Test-only kernel for wave_polarization_parity_tests.cpp: scatters a camera measurement through one volume event of
// the engine's wave_polarization.slang on cases from the host, so the host can compare every result with the CPU twin
// (src/wave_polarization.cpp) and the induced-dipole reference. wave_polarization_parity_layout.h owns the ABI.
#include "raster_bindings.slang"
#include "wave_polarization.slang"
#include "wave_polarization_parity_layout.h"

LUDUS_SHADER_BINDING(LUDUS_WAVE_POLARIZATION_PARITY_CASES_BINDING) RWStructuredBuffer<uint4> Cases;
LUDUS_SHADER_BINDING(LUDUS_WAVE_POLARIZATION_PARITY_RESULTS_BINDING) RWStructuredBuffer<uint4> Results;

uint4 ReadCase(uint caseIndex, uint record)
{
    return Cases[caseIndex * LUDUS_WAVE_POLARIZATION_PARITY_CASE_RECORDS + record];
}

void WriteResult(uint caseIndex, uint record, float4 value)
{
    Results[caseIndex * LUDUS_WAVE_POLARIZATION_PARITY_RESULT_RECORDS + record] = asuint(value);
}

[shader("compute")][numthreads(LUDUS_WAVE_POLARIZATION_PARITY_GROUP_SIZE, 1, 1)] void
WavePolarizationParityMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint caseIndex = dispatchThreadId.x;
    if (caseIndex >= LUDUS_WAVE_POLARIZATION_PARITY_CASE_COUNT)
        return;
    uint4 incident = ReadCase(caseIndex, 0);
    uint4 scattered = ReadCase(caseIndex, 1);
    float3 incidentWorld = asfloat(incident.xyz);
    float3 scatteredWorld = asfloat(scattered.xyz);
    float3 analyzerWorld = asfloat(ReadCase(caseIndex, 2).xyz);
    float3 lightAxisWorld = asfloat(ReadCase(caseIndex, 3).xyz);
    WavePhaseModel model = WavePhaseModel(incident.w);
    float cosine = clamp(dot(incidentWorld, scatteredWorld), -1.0, 1.0);
    WavePolarization state = MakeWaveSensorPolarization(scatteredWorld, analyzerWorld, scattered.w != 0);
    ScatterWavePhasePolarization(state, incidentWorld, model);
    WriteResult(caseIndex, 0, state.Covector);
    WriteResult(caseIndex, 1, float4(state.AxisWorld, EvaluateWavePhase(model, cosine)));
    WriteResult(caseIndex, 2, float4(state.PropagationWorld, MeasureWaveUnpolarized(state)));
    WriteResult(caseIndex, 3, MakeWavePhaseMueller(model, cosine));
    WriteResult(caseIndex, 4, float4(MeasureWaveLinearPolarizer(state, lightAxisWorld), 0, 0, 0));
}
