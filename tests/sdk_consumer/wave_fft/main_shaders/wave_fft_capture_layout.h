#pragma once
// Shared physical fixture for the authored capture and the direct-transform tests (metres).
#define LUDUS_FFT_CAPTURE_WAVELENGTH_WORLD (1.0 / 64.0)
#define LUDUS_FFT_CAPTURE_DISTANCE_WORLD 4
#define LUDUS_FFT_CAPTURE_DEPTH_WORLD 2
#define LUDUS_FFT_CAPTURE_LEFT_WORLD 0.047
#define LUDUS_FFT_CAPTURE_BOTTOM_WORLD (-0.071)
#define LUDUS_FFT_CAPTURE_OUTER_EDGE_WORLD 1
#define LUDUS_FFT_CAPTURE_SHIFT_WORLD 2
#define LUDUS_FFT_CAPTURE_EXTENT 2
// Store linear channels 0.5 + 0.5 * Re, 0.5 + 0.5 * Im, and power.
#define LUDUS_FFT_CAPTURE_COMPONENT_SCALE 0.5
