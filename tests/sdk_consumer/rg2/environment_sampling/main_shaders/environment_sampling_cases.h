#pragma once

// Case table of the environment sampling fixture, shared by its Slang callbacks and the C++ checks
// (environment_sampling_checks.h). Work item i draws one light sample and evaluates one probe direction. Probes visit
// the texels of a GRID_WIDTH x GRID_HEIGHT latitude/longitude grid in turn, at three positions across and three down
// each texel, so they fall on both sides of the longitude seam, beside both poles and beside every texel edge.
#define ENVIRONMENT_SAMPLING_CASE_COUNT 4096
#define ENVIRONMENT_SAMPLING_GRID_WIDTH 16
#define ENVIRONMENT_SAMPLING_GRID_HEIGHT 8
#define ENVIRONMENT_SAMPLING_POSITIONS_PER_AXIS 3
// Distance of the outer probe positions from a texel's edges, as a fraction of the texel. It exceeds the rounding of
// a direction's longitude and latitude on every backend.
#define ENVIRONMENT_SAMPLING_EDGE_FRACTION 0.005f
