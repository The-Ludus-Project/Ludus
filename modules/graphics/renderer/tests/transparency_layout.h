#pragma once

// Crossing Sheets wire format. Scene starts with (width, height, sheet count, K),
// (mode, blocker depth, seed, stochastic samples), blocker rectangle and opaque color.
// Each sheet has a pixel rectangle, (z, dz/dx, dz/dy, submitted ID) and premultiplied RGBA.
// All positions are evaluated at pixel centers. Sheet array indices are stable tie keys.
#define TRIAL_SCENE_SLOT 0
#define TRIAL_SCRATCH_SLOT 1
#define TRIAL_IMAGE_SLOT 2
#define TRIAL_RAW_SLOT 3
#define TRIAL_WIDTH 96
#define TRIAL_HEIGHT 56
#define TRIAL_VERTICES 3
#define TRIAL_MAX_PASSES 5
#define TRIAL_FRAMES 40
#define TRIAL_HEADER_VECTORS 4
#define TRIAL_SHEET_VECTORS 3
#define TRIAL_MAX_SHEETS 32
#define TRIAL_MAX_CAP 8
#define TRIAL_TILE_WIDTH 8
#define TRIAL_OBJECT 0
#define TRIAL_FIXED 1
#define TRIAL_POOL 2
#define TRIAL_VARIABLE 3
#define TRIAL_TAIL 4
#define TRIAL_WEIGHTED 5
#define TRIAL_MOMENTS 6
// One count, offset and retained length per pixel, then an arena of K uints per pixel.
#define TRIAL_CONTROL_WORDS 3
#define TRIAL_AGGREGATE_WORDS 5
#define TRIAL_COVERAGE 7
#define TRIAL_INDEPENDENT 8
#define TRIAL_SHARED 9
#define TRIAL_STRATIFIED 10
#define TRIAL_LAYERED 11
#define TRIAL_SAMPLES 4
