#pragma once
// Polarimetric wave tracing (polarimetric-wave-tracing.md, "Phase matrices of volume events"): one CPU/GPU owner for
// the tags of the declared phase models of medium and subsurface scattering events. WavePhaseModel in
// wave_polarization.slang and in src/internal/wave_polarization.h names them.
// The isotropic phase function and an ideal depolarizer, as for the depolarized share of a surface event.
#define LUDUS_WAVE_PHASE_MODEL_DEPOLARIZING 0
// Rayleigh scattering by small, optically isotropic spheres.
#define LUDUS_WAVE_PHASE_MODEL_RAYLEIGH 1
