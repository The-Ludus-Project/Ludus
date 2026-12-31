#pragma once

// Host/shader schema of vertex-stage matrix-palette skinning (renderer_skinning.luslh, renderer_motion.lusl,
// src/skinning.cpp). The lit recipes own bindings 0 to 10 and the RHI reserves 14 and 15 for runtime arrays.

// Per-vertex influences and the palettes of the current and previously presented poses.
#define LUDUS_SKIN_INFLUENCE_BINDING 11
#define LUDUS_SKIN_PALETTE_BINDING 12
#define LUDUS_SKIN_PREVIOUS_PALETTE_BINDING 13
// An influence record is two four-word elements: palette indices, then binary32 weights stored as words.
#define LUDUS_SKIN_INFLUENCE_WORDS 2
#define LUDUS_SKIN_INFLUENCE_WEIGHT_WORD 1
// A palette entry is the three rows of an affine bind-mesh to posed-mesh transform.
#define LUDUS_SKIN_PALETTE_ROWS 3
// Vertex in terrain_normals.h, viewed as consecutive four-float records.
#define LUDUS_SKIN_VERTEX_WORDS 5
#define LUDUS_SKIN_GROUP_WIDTH 64
