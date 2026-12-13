#pragma once

// ABI shared by wave_polarization_parity_tests.cpp and wave_polarization_parity.slang. Invocation c reads case c, four
// uint4 records of float bits (u: uint):
//   0: incident propagation xyz, WavePhaseModel (u)   2: analyzer axis xyz, 0
//   1: scattered propagation xyz, has analyzer (u)    3: light polarizer axis xyz, 0
// and writes five records of float bits: the scattered covector; its frame axis xyz and the phase function; its
// propagation xyz and the unpolarized measurement; the phase Mueller matrix; and the measurement through the light
// polarizer, 0, 0, 0.
#define LUDUS_WAVE_POLARIZATION_PARITY_CASES_BINDING 0
#define LUDUS_WAVE_POLARIZATION_PARITY_RESULTS_BINDING 1
#define LUDUS_WAVE_POLARIZATION_PARITY_CASE_RECORDS 4
#define LUDUS_WAVE_POLARIZATION_PARITY_RESULT_RECORDS 5
#define LUDUS_WAVE_POLARIZATION_PARITY_GROUP_SIZE 64
#define LUDUS_WAVE_POLARIZATION_PARITY_CASE_COUNT 64
