#pragma once
// One uint4 settings record (distance A, distance B, wavelength, half width, in metres), then one
// record per complex input cell (binary32 real/imaginary in xy). Output stores complex xy per cell,
// for each fixture and operation. The host submits one invocation per fixture/operation pair.
#define LUDUS_WAVE_FFT_SETTINGS_RECORDS 1
#define LUDUS_WAVE_FFT_OPERATION_COUNT 4
#define LUDUS_WAVE_FFT_FORWARD 0
#define LUDUS_WAVE_FFT_IDENTITY 1
#define LUDUS_WAVE_FFT_PROPAGATE 2
#define LUDUS_WAVE_FFT_COMPOSE 3
