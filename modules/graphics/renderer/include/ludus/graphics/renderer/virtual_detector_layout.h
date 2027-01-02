/// \file virtual_detector_layout.h
/// The virtual detector's shared limits, its scene words and the records that a graph writes for it, shared by native
/// consumers and scene_detector.slang. docs/development/render-graph-diffraction-templates.md, "Measure a field on a
/// virtual detector", owns the contract.
///
/// The fixed knife-edge slice uses these constants on the CPU and GPU.
/// - `LUDUS_SLICE_HALF_WIDTH_WORLD` and `LUDUS_SLICE_HEIGHT_WORLD` give the X half width and full Y height in metres.
/// - `LUDUS_SLICE_SEED_LIMIT` is the first crossing seed without roots. Retain these null draws in the mean.
/// - `LUDUS_SLICE_KEY` is the low word of the replay key. Its high word is zero.
/// - `LUDUS_SLICE_DRAWS` counts all draws per estimate. `LUDUS_SLICE_GRID_SIDE` counts midpoints per axis.
/// - `LUDUS_SLICE_UNIFORM_X` and `LUDUS_SLICE_UNIFORM_Y` select the random dimensions for uniform area sampling.
/// - `LUDUS_SLICE_METHOD_COUNT` counts output powers, ordered slice, uniform area and midpoint.
#pragma once

// Most cells, and most field samples over all cells, of one detector. A buffer-only scene pass launches one work item
// per sample, so both are also the capacities of the graph's buffers.
#define LUDUS_DETECTOR_MAX_CELLS 16384U
#define LUDUS_DETECTOR_MAX_SAMPLES 65536U
// Most midpoint samples per axis of a cell's footprint. One samples the cell's centre only.
#define LUDUS_DETECTOR_MAX_FOOTPRINT_SAMPLES 4U
// Most edges of half-planes and planar masks that one measurement adds, and the visibility queries that one sample then
// spends: the direct path and two legs per edge.
#define LUDUS_DETECTOR_MAX_EDGES 4U
#define LUDUS_DETECTOR_VISIBILITY_QUERIES 9U

// Validity of the field model, applied alike by the shader and the CPU oracle.
// Smallest kL of a point source's edge field. Against the exact point-source half-plane solution the field's error is
// at most 0.012 / kL of the unobstructed field, so 0.0012 here. A plane wave's half-plane field is exact at every kL.
#define LUDUS_DETECTOR_MINIMUM_DISTANCE_WAVENUMBER 10.0
// Largest admitted bound, in radians, on the binary32 rounding of an edge path's phase, and the bound's factors: unit
// roundoffs per direction and per path length.
#define LUDUS_DETECTOR_MAXIMUM_PHASE_ERROR_RADIANS 0.005
#define LUDUS_DETECTOR_UNIT_ROUNDOFF 0.000000119209290
#define LUDUS_DETECTOR_DIRECTION_ROUNDOFFS 2.0
#define LUDUS_DETECTOR_PATH_ROUNDOFFS 4.0
// A visibility segment leaves out this share of the largest coordinate at both ends, so a wall that the detector lies
// on, or a fixture that holds the source, does not block it through rounding.
#define LUDUS_DETECTOR_SEGMENT_MARGIN 0.00001

// Component of the voxel directory's first word that holds the relative offset of the detector's scene words; zero for
// a scene without a detector. LUDUS_FIELD_DIRECTORY_COMPONENT (scene_query_layout.h) is the word's other offset.
#define LUDUS_DETECTOR_DIRECTORY_COMPONENT 2U
// Scene words of the detector, at that offset.
// 0: centre.xyz, wavelength; 1: axis X.xyz, width; 2: axis Y.xyz, height, in metres.
// 3: columns, rows, footprint samples per axis, options; 4: detector and light identities, each low then high.
// 5: point light position, or the unit propagation direction of a directional light.
#define LUDUS_DETECTOR_SCENE_WORDS 6U
#define LUDUS_DETECTOR_AXIS_X_WORD 1U
#define LUDUS_DETECTOR_AXIS_Y_WORD 2U
#define LUDUS_DETECTOR_GRID_WORD 3U
#define LUDUS_DETECTOR_IDENTITY_WORD 4U
#define LUDUS_DETECTOR_SOURCE_WORD 5U
// Options: bit 0 lets geometry without a diffraction model block paths, bit 1 marks a plane wave, bit 2 selects the X
// ramp. Bits [8, 16) hold the status that a scene without a supported source or geometry gives every cell (zero:
// supported).
#define LUDUS_DETECTOR_OPTION_BLOCK_ONLY 1U
#define LUDUS_DETECTOR_OPTION_PLANE_WAVE 2U
#define LUDUS_DETECTOR_OPTION_LINEAR_X_V1 4U
#define LUDUS_DETECTOR_OPTION_STATUS_SHIFT 8U
#define LUDUS_DETECTOR_OPTION_STATUS_MASK 0xffU

// Status of a sample or cell. Zero is memory that no pass wrote; every value above Measured is unresolved and carries
// no field.
#define LUDUS_DETECTOR_STATUS_UNWRITTEN 0U
#define LUDUS_DETECTOR_STATUS_MEASURED 1U
#define LUDUS_DETECTOR_STATUS_SOURCE_COUNT 2U
#define LUDUS_DETECTOR_STATUS_SOURCE_KIND 3U
#define LUDUS_DETECTOR_STATUS_SOURCE_EXTENT 4U
#define LUDUS_DETECTOR_STATUS_EDGE_CAPACITY 5U
#define LUDUS_DETECTOR_STATUS_VOXEL_GEOMETRY 6U
#define LUDUS_DETECTOR_STATUS_UNMODELLED_GEOMETRY 7U
#define LUDUS_DETECTOR_STATUS_MULTIPLE_DIFFRACTION 8U
#define LUDUS_DETECTOR_STATUS_EDGE_PLANE 9U
#define LUDUS_DETECTOR_STATUS_NEAR_EDGE 10U
#define LUDUS_DETECTOR_STATUS_PHASE_PRECISION 11U
#define LUDUS_DETECTOR_STATUS_QUERY_FAILURE 12U
#define LUDUS_DETECTOR_STATUS_FIELD_GEOMETRY 13U
#define LUDUS_DETECTOR_STATUS_COUNT 14U

// Record header: bits [0, 8) hold the layout revision and [8, 16) the status. Bit 16 marks a visible direct path and
// bit 17 a path that geometry without a diffraction model blocked. Bit 18 identifies the linear X response.
#define LUDUS_DETECTOR_RECORD_REVISION 1U
#define LUDUS_DETECTOR_HEADER_REVISION_MASK 0xffU
#define LUDUS_DETECTOR_HEADER_STATUS_SHIFT 8U
#define LUDUS_DETECTOR_HEADER_STATUS_MASK 0xffU
#define LUDUS_DETECTOR_HEADER_DIRECT 0x10000U
#define LUDUS_DETECTOR_HEADER_BLOCKED 0x20000U
#define LUDUS_DETECTOR_HEADER_LINEAR_X_V1 0x40000U
// Bit 19 marks omitted diffraction terms. All screens still block rays.
#define LUDUS_DETECTOR_HEADER_OMITTED 0x80000U
// One sample, two uint4 words: field.xy and diffracted field.xy as float bits, then header, linear sensitivity
// as float bits (unused for uniform response) and two zeros.
#define LUDUS_DETECTOR_SAMPLE_BYTES 32U
// One cell, three uint4 words. 0: field.xy at the centre, relative power over the footprint, header. 1: centre
// position in metres, columns | rows << 16. 2: diffracted field.xy at the centre, scene generation low and high.
#define LUDUS_DETECTOR_CELL_WORDS 3U
#define LUDUS_DETECTOR_CELL_BYTES 48U
#define LUDUS_DETECTOR_EXTENT_ROWS_SHIFT 16U
#define LUDUS_DETECTOR_EXTENT_MASK 0xffffU

// Fixed knife-edge slice experiment. See the file description for units and random dimensions.
#define LUDUS_SLICE_HALF_WIDTH_WORLD 0.0625
#define LUDUS_SLICE_HEIGHT_WORLD 0.0625
#define LUDUS_SLICE_SEED_LIMIT 0.75
#define LUDUS_SLICE_KEY 3690U
#define LUDUS_SLICE_DRAWS 16384U
#define LUDUS_SLICE_GRID_SIDE 128U
#define LUDUS_SLICE_UNIFORM_X 3U
#define LUDUS_SLICE_UNIFORM_Y 4U
#define LUDUS_SLICE_METHOD_COUNT 3U
