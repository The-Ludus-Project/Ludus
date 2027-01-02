#pragma once

// Shared with renderer_lit.slang. A probe owns six ambient-cube texels followed by
// six face-major visibility maps. Faces are ordered +X, -X, +Y, -Y, +Z, -Z.
// Each visibility texel stores four depths in RGBA order: (0, 0), (1, 0),
// (0, 1), (1, 1). Offsets use the same face and clamp at its edge.
#define LUDUS_GI_PROBE_FACES 6
#define LUDUS_GI_PROBE_FACE_WIDTH 16
#define LUDUS_GI_PROBE_FACE_TEXELS (LUDUS_GI_PROBE_FACE_WIDTH * LUDUS_GI_PROBE_FACE_WIDTH)
#define LUDUS_GI_PROBE_VISIBILITY_TEXELS (LUDUS_GI_PROBE_FACES * LUDUS_GI_PROBE_FACE_TEXELS)
#define LUDUS_GI_PROBE_TEXELS (LUDUS_GI_PROBE_FACES + LUDUS_GI_PROBE_VISIBILITY_TEXELS)
// The changed width rejects every older nearest-depth atlas on load. It also
// keeps the largest supported grid within the previous maximum atlas height.
#define LUDUS_GI_PROBE_ATLAS_WIDTH 1024
#define LUDUS_GI_PROBE_DEPTH_CELLS 2
// Bias in cell units covers rounding of the two-cell UNORM8 depth range.
#define LUDUS_GI_PROBE_DEPTH_BIAS_CELLS (1.0F / 128.0F)
// Suppress sub-footprint visibility that can dominate renormalized probe weights.
#define LUDUS_GI_PROBE_MIN_VISIBLE_COVERAGE 0.75F

// Live DDGI storage. Three float4s describe the grid, then two per octahedral bin.
#define LUDUS_DDGI_GRID_WORDS 3
#define LUDUS_DDGI_EDGE 8
#define LUDUS_DDGI_BINS (LUDUS_DDGI_EDGE * LUDUS_DDGI_EDGE)
#define LUDUS_DDGI_BIN_WORDS 2
#define LUDUS_DDGI_LIGHT_WORDS 3
#define LUDUS_DDGI_TRIANGLE_WORDS 4
#define LUDUS_DDGI_RAYS 128
#define LUDUS_DDGI_QUERY_SLOT 0
#define LUDUS_DDGI_INPUT_SLOT 1
#define LUDUS_DDGI_OUTPUT_SLOT 2
// A budgeted refresh spreads one whole-field refresh over eight frames. Each frame traces LUDUS_DDGI_RAYS rays in every
// block of 2 x 2 x 2 probes.
#define LUDUS_DDGI_SCHEDULE_SLOT 3
#define LUDUS_DDGI_BLOCK_EDGE 2
#define LUDUS_DDGI_CYCLE_FRAMES 8
#define LUDUS_DDGI_FRAME_RAYS (LUDUS_DDGI_RAYS / LUDUS_DDGI_CYCLE_FRAMES)
