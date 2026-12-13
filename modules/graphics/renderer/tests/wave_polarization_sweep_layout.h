#pragma once
// Shared layout of the polarization frame-sweep probe (wave_polarization_sweep_gpu.slang): one float4 buffer of
// LUDUS_WAVE_POLARIZATION_SWEEP_CASE_RECORDS records per case. Input records: the sensor's propagation (xyz) and a
// nonzero w for an analyzer; the analyzer axis (xyz) and the event count (w); the light polarizer's axis (xyz) and a
// nonzero w for a light polarizer; the sensor frame's turn (x = cosine, y = sine) and the ellipticity angles in
// radians of the analyzer (z) and the light polarizer (w; issue #2957); then per event, light first, the incident
// direction (xyz) and polarizing weight (w), the normal (xyz) and cosine (w), and the complex index (xy), kind
// (z: LUDUS_WAVE_POLARIZATION_SWEEP_*_KIND) and flags (w: the LUDUS_WAVE_POLARIZATION_SWEEP_*_FLAG bits). The kernel
// writes the covector, the frame axis (xyz) and measurement (w), the propagation (xyz) and each event's
// normalized Mueller matrix into the output records. Kinds and flags are small integers stored as floats.
#define LUDUS_WAVE_POLARIZATION_SWEEP_GROUP_SIZE 64
#define LUDUS_WAVE_POLARIZATION_SWEEP_CASE_RECORDS 16
#define LUDUS_WAVE_POLARIZATION_SWEEP_MAX_EVENTS 2
#define LUDUS_WAVE_POLARIZATION_SWEEP_SENSOR_RECORD 0
#define LUDUS_WAVE_POLARIZATION_SWEEP_ANALYZER_RECORD 1
#define LUDUS_WAVE_POLARIZATION_SWEEP_LIGHT_RECORD 2
#define LUDUS_WAVE_POLARIZATION_SWEEP_TURN_RECORD 3
#define LUDUS_WAVE_POLARIZATION_SWEEP_EVENT_RECORD 4
#define LUDUS_WAVE_POLARIZATION_SWEEP_EVENT_RECORDS 3
#define LUDUS_WAVE_POLARIZATION_SWEEP_COVECTOR_RECORD 10
#define LUDUS_WAVE_POLARIZATION_SWEEP_AXIS_RECORD 11
#define LUDUS_WAVE_POLARIZATION_SWEEP_PROPAGATION_RECORD 12
#define LUDUS_WAVE_POLARIZATION_SWEEP_MUELLER_RECORD 13
#define LUDUS_WAVE_POLARIZATION_SWEEP_CONDUCTOR_KIND 0
#define LUDUS_WAVE_POLARIZATION_SWEEP_DIELECTRIC_KIND 1
#define LUDUS_WAVE_POLARIZATION_SWEEP_THIN_FLAG 1
#define LUDUS_WAVE_POLARIZATION_SWEEP_INSIDE_FLAG 2
#define LUDUS_WAVE_POLARIZATION_SWEEP_REFLECTED_FLAG 4
