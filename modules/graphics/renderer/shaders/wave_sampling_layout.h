#pragma once
// Wave-aware light-point sampling of optical connections (render-graph-authoring.md, "Wave-aware light sampling"): one
// CPU/GPU owner for the proposal's term capacity, its trial cap and the series thresholds of its normalization.
// Coherent terms of one light segment's model: the ballistic term and up to seven diffracting edges.
#define LUDUS_WAVE_SAMPLING_TERMS 8
// Rejection trials of one light point; the last trial is taken without an acceptance test.
#define LUDUS_WAVE_SAMPLING_TRIALS 8
// Random dimensions of one later trial: a barycentric pair, then its acceptance draw.
#define LUDUS_WAVE_SAMPLING_TRIAL_DIMENSIONS 3
// Random dimensions of one sampled light point: the first trial's acceptance draw, then a barycentric pair and an
// acceptance draw for every later trial. The first trial's point is the classical proposal's.
#define LUDUS_WAVE_SAMPLING_DIMENSIONS (1 + LUDUS_WAVE_SAMPLING_TRIAL_DIMENSIONS * (LUDUS_WAVE_SAMPLING_TRIALS - 1))
// A triangle's characteristic function takes its power series about the middle phase when the three corner phases
// span less than this many radians; the series then needs LUDUS_WAVE_SAMPLING_SERIES_TERMS terms for a remainder
// below 1e-14.
#define LUDUS_WAVE_SAMPLING_SERIES_SPREAD 2.0
#define LUDUS_WAVE_SAMPLING_SERIES_TERMS 20
// (exp(i x) - 1) / (i x) takes its power series below this |x|, with LUDUS_WAVE_SAMPLING_DIFFERENCE_TERMS terms.
#define LUDUS_WAVE_SAMPLING_DIFFERENCE_SERIES_ARGUMENT 0.5
#define LUDUS_WAVE_SAMPLING_DIFFERENCE_TERMS 12
