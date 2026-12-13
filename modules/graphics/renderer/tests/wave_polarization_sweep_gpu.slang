// Test-only kernel for wave_polarization_sweep_gpu_tests.cpp (issue #2954): runs the engine's polarimetric helpers
// (wave_polarization.slang) on the frame-singularity sweep of wave_polarization_sweep.h, as the transport does: the
// sensor's covector, turned into another frame, scattered backward through each event's Mueller matrix and measured
// behind the light's polarizer. wave_polarization_sweep_layout.h owns the buffer layout.
#include "raster_bindings.slang"
#include "wave_polarization.slang"
#include "wave_polarization_sweep_layout.h"

LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Cases;

/// The event's Mueller matrix: SweepEventKind in wave_polarization_sweep.h.
enum WavePolarizationSweepKind : uint
{
    Conductor = LUDUS_WAVE_POLARIZATION_SWEEP_CONDUCTOR_KIND,
    Dielectric = LUDUS_WAVE_POLARIZATION_SWEEP_DIELECTRIC_KIND,
};

float4 ReadSweepRecord(uint caseIndex, uint record)
{
    return Cases[caseIndex * LUDUS_WAVE_POLARIZATION_SWEEP_CASE_RECORDS + record];
}

void WriteSweepRecord(uint caseIndex, uint record, float4 value)
{
    Cases[caseIndex * LUDUS_WAVE_POLARIZATION_SWEEP_CASE_RECORDS + record] = value;
}

[shader("compute")][numthreads(LUDUS_WAVE_POLARIZATION_SWEEP_GROUP_SIZE, 1, 1)] void
WavePolarizationSweepMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint caseIndex = dispatchThreadId.x;
    float4 sensor = ReadSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_SENSOR_RECORD);
    float4 analyzer = ReadSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_ANALYZER_RECORD);
    float4 light = ReadSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_LIGHT_RECORD);
    float4 turnRecord = ReadSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_TURN_RECORD);
    float2 turn = turnRecord.xy;
    float analyzerEllipticity = turnRecord.z;
    float lightEllipticity = turnRecord.w;
    uint eventCount = min(uint(analyzer.w), LUDUS_WAVE_POLARIZATION_SWEEP_MAX_EVENTS);
    WavePolarization state = sensor.w != 0 && analyzerEllipticity != 0
                                 ? MakeWaveEllipticalSensorPolarization(sensor.xyz, analyzer.xyz, analyzerEllipticity)
                                 : MakeWaveSensorPolarization(sensor.xyz, analyzer.xyz, sensor.w != 0);
    float3 axisYWorld = cross(state.PropagationWorld, state.AxisWorld);
    state.AxisWorld = state.AxisWorld * turn.x + axisYWorld * turn.y;
    state.Covector = RotateWaveStokesToAxis(state.Covector, turn);
    for (uint step = 0; step < eventCount; ++step)
    {
        uint eventIndex = eventCount - 1 - step;
        uint record =
            LUDUS_WAVE_POLARIZATION_SWEEP_EVENT_RECORD + eventIndex * LUDUS_WAVE_POLARIZATION_SWEEP_EVENT_RECORDS;
        float4 incident = ReadSweepRecord(caseIndex, record);
        float4 normal = ReadSweepRecord(caseIndex, record + 1);
        float4 material = ReadSweepRecord(caseIndex, record + 2);
        WavePolarizationSweepKind kind = WavePolarizationSweepKind(uint(material.z));
        uint flags = uint(material.w);
        float4 mueller = kind == WavePolarizationSweepKind::Conductor
                             ? MakeWaveConductorMueller(normal.w, material.xy)
                             : MakeWaveDielectricMueller(normal.w,
                                                         material.x,
                                                         (flags & LUDUS_WAVE_POLARIZATION_SWEEP_THIN_FLAG) != 0,
                                                         (flags & LUDUS_WAVE_POLARIZATION_SWEEP_INSIDE_FLAG) != 0,
                                                         (flags & LUDUS_WAVE_POLARIZATION_SWEEP_REFLECTED_FLAG) != 0);
        WriteSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_MUELLER_RECORD + eventIndex, mueller);
        ScatterWavePolarization(state, incident.xyz, normal.xyz, mueller, incident.w);
    }
    float measurement = MeasureWaveUnpolarized(state);
    if (light.w != 0)
        measurement = lightEllipticity != 0 ? MeasureWaveEllipticalPolarizer(state, light.xyz, lightEllipticity)
                                            : MeasureWaveLinearPolarizer(state, light.xyz);
    WriteSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_COVECTOR_RECORD, state.Covector);
    WriteSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_AXIS_RECORD, float4(state.AxisWorld, measurement));
    WriteSweepRecord(caseIndex, LUDUS_WAVE_POLARIZATION_SWEEP_PROPAGATION_RECORD, float4(state.PropagationWorld, 0));
}
