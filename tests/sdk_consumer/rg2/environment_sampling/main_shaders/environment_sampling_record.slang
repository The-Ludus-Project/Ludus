#pragma once

// One fixture case. Drawn: direction and conditional density of an environment light sample. Incident: its radiance and
// the density evaluated for its direction. Probe: a fixed direction and the density evaluated for it. State: whether
// the draw has a sample, a latched failure, and the density and Y radiance that a ray leaving along the probe reports.
struct EnvironmentSamplingRecord
{
    float4 Drawn;
    float4 Incident;
    float4 Probe;
    uint4 State;
};
