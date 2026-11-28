#pragma once

// Private GPU-compute RT1 ABI, shared verbatim by host dispatch/readback and
// renderer_reference.slang. The packed scene and Parameters block reuse the GPU
// preview layout (renderer_gpu_preview_layout.h); strides count 16-byte words.
// Update the kernel version when changing anything below.
#define LUDUS_REFERENCE_KERNEL_VERSION 15

#define LUDUS_REFERENCE_PARAMETERS_BINDING 0
#define LUDUS_REFERENCE_SCENE_BINDING 1
#define LUDUS_REFERENCE_ACCUMULATION_BINDING 2
#define LUDUS_REFERENCE_STATUS_BINDING 3
#define LUDUS_REFERENCE_TEXELS_BINDING 4
// The renderer's LTC table (ltc_table_layout.h), read by both resampled ReferenceLightSampling modes and
// declared last: Slang numbers Metal buffers in declaration order.
#define LUDUS_REFERENCE_LTC_TABLE_BINDING 5
// RT1's GGX albedo table (ggx_albedo_table_layout.h), read by ReferenceMaterialProfile::MultipleScatteringGgx.
#define LUDUS_REFERENCE_GGX_ALBEDO_TABLE_BINDING 6
#define LUDUS_REFERENCE_BINDING_COUNT 7

// An optional bounded absorbing medium (ReferenceMediumDescription) follows the packed scene words: one header
// word with the absorption per world metre in XYZ, then LUDUS_REFERENCE_MEDIUM_TRIANGLE_WORDS corner words per
// boundary triangle. Parameters Tile.y holds the header's word offset and Tile.z the triangle count; zero
// triangles is vacuum.
// A fixed primary ray uses two scene words (world-space origin and unit direction).
#define LUDUS_REFERENCE_PROBE_RAY_WORDS 2
#define LUDUS_REFERENCE_MEDIUM_HEADER_WORDS 1
#define LUDUS_REFERENCE_MEDIUM_TRIANGLE_WORDS 3

// Parameters Sampling.z flag selecting ReferenceLightSampling::ResampledProjectedSolidAngle; the low bits keep the
// camera and opacity flags of renderer_gpu_preview_layout.h. ResampledFormFactor sets both flags.
#define LUDUS_REFERENCE_RESAMPLED_LIGHT_FLAG 64
// With LUDUS_REFERENCE_RESAMPLED_LIGHT_FLAG: ReferenceLightSampling::ResampledFormFactor (sampler version 3), whose
// target approximates both integrals with Hill and Heitz's clipped form factor.
#define LUDUS_REFERENCE_FORM_FACTOR_TARGET_FLAG 128
// Parameters Sampling.z flag selecting ReferenceMaterialProfile::MultipleScatteringGgx.
#define LUDUS_REFERENCE_MULTIPLE_SCATTERING_FLAG 256
// Parameters Sampling.z flag selecting ReferenceOpticalConnection::UtdEdgeDiffraction for optical connections.
#define LUDUS_REFERENCE_UTD_CONNECTION_FLAG 512
// Parameters Sampling.z flag selecting ReferenceOpticalConnection::FraunhoferEdgeDiffraction for optical connections.
#define LUDUS_REFERENCE_FRAUNHOFER_CONNECTION_FLAG 1024
// Parameters Sampling.z flag selecting ReferenceOpticalSpectrum::Visible for optical captures.
#define LUDUS_REFERENCE_VISIBLE_SPECTRUM_FLAG 2048
// Parameters Sampling.z flag selecting ReferenceOpticalPathSampling::Bidirectional for optical captures.
#define LUDUS_REFERENCE_BIDIRECTIONAL_FLAG 4096

// Sampler 4 keeps the version-1 addresses and reserves a separate dimension per
// depth after all version-2/3 bounce dimensions. Tile.x carries the directional
// prefix length in the packed analytic light table.
#define LUDUS_REFERENCE_DIRECTIONAL_FIRST_DIMENSION                                                                    \
    (LUDUS_PATH_RANDOM_FIRST_BOUNCE_DIMENSION +                                                                        \
     LUDUS_REFERENCE_MAX_DEPTH * LUDUS_PATH_RANDOM_VERSION2_DIMENSIONS_PER_BOUNCE)
// A directional light with a positive angular radius draws its disk direction from the two dimensions at
// DIRECTIONAL_DISK_FIRST + DIRECTIONAL_DISK_DIMENSIONS * depth, after every directional selection dimension, in every
// sampling mode. A delta light draws none, so its addresses and output are unchanged.
#define LUDUS_REFERENCE_DIRECTIONAL_DISK_FIRST_DIMENSION                                                               \
    (LUDUS_REFERENCE_DIRECTIONAL_FIRST_DIMENSION + LUDUS_REFERENCE_MAX_DEPTH)
#define LUDUS_REFERENCE_DIRECTIONAL_DISK_DIMENSIONS 2
// ReferenceOpticalSpectrum::Visible draws each path's wavelength from this dimension, after every directional disk
// dimension, in every sampling mode. Monochromatic captures draw none, so their addresses and output are unchanged.
#define LUDUS_REFERENCE_WAVELENGTH_DIMENSION                                                                           \
    (LUDUS_REFERENCE_DIRECTIONAL_DISK_FIRST_DIMENSION +                                                                \
     LUDUS_REFERENCE_MAX_DEPTH * LUDUS_REFERENCE_DIRECTIONAL_DISK_DIMENSIONS)
// ReferenceOpticalPathSampling::Bidirectional draws the light subpath of the camera vertex at `depth` from the
// LIGHT_VERTEX_DIMENSIONS dimensions at LIGHT_VERTEX_FIRST + LIGHT_VERTEX_DIMENSIONS * depth, after the wavelength,
// in the order of the LIGHT_VERTEX_*_SLOT offsets below. Camera-subpath captures draw none, so their addresses and
// output are unchanged.
#define LUDUS_REFERENCE_LIGHT_VERTEX_FIRST_DIMENSION (LUDUS_REFERENCE_WAVELENGTH_DIMENSION + 1)
#define LUDUS_REFERENCE_LIGHT_VERTEX_DIMENSIONS 8
#define LUDUS_REFERENCE_LIGHT_VERTEX_SELECTION_SLOT 0
#define LUDUS_REFERENCE_LIGHT_VERTEX_EMITTER_SLOT 1
#define LUDUS_REFERENCE_LIGHT_VERTEX_POSITION_FIRST_SLOT 2
#define LUDUS_REFERENCE_LIGHT_VERTEX_POSITION_SECOND_SLOT 3
#define LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_FIRST_SLOT 4
#define LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_SECOND_SLOT 5
// The side of a two-sided emitter that the light ray leaves.
#define LUDUS_REFERENCE_LIGHT_VERTEX_SIDE_SLOT 6

// Sampler version 2 bounce slots (docs/architecture/many-area-light-sampling-reference-review.md, "Random layout,
// sampler version 2"). Slots 0-7 keep their version-1 meanings, with slots 1-2 also holding the diffuse
// projected-solid-angle sample; 10-11 and 84-127 are reserved. Candidate i draws its power-CDF ticket at
// RIS_CANDIDATE_FIRST_SLOT + 2i and its reservoir ticket at the next slot; normalization candidate k draws at
// RIS_NORMALIZATION_FIRST_SLOT + k. The counts and slots are frozen constants of version 2.
#define LUDUS_REFERENCE_LTC_FIRST_SLOT 8
#define LUDUS_REFERENCE_RIS_CANDIDATE_FIRST_SLOT 12
#define LUDUS_REFERENCE_RIS_SLOTS_PER_CANDIDATE 2
#define LUDUS_REFERENCE_RIS_CANDIDATE_COUNT 32
#define LUDUS_REFERENCE_RIS_NORMALIZATION_FIRST_SLOT 76
#define LUDUS_REFERENCE_RIS_NORMALIZATION_CANDIDATE_COUNT 8
// Sampler version 3 keeps version 2's slots and has frozen counts of its own, at most version 2's, so candidate i and
// normalization candidate k read the same slots as in version 2. The review's "Approximate target measurements" chose
// them; they equal version 2's because fewer candidates cost RT1 more error than they saved time.
#define LUDUS_REFERENCE_FORM_FACTOR_RIS_CANDIDATE_COUNT 32
#define LUDUS_REFERENCE_FORM_FACTOR_RIS_NORMALIZATION_CANDIDATE_COUNT 8

// Accumulation holds every pixel's committed sums first, then their compensation
// terms. Sum word 0 is emission plus the committed sample count, word 1 direct plus
// the pixel's dispatch status, word 2 indirect transport plus its validation failure code.
#define LUDUS_REFERENCE_SUM_WORDS 3
#define LUDUS_REFERENCE_PIXEL_WORDS 6

// Status words written by the reduction pass: (minimum samples, maximum samples,
// committed pixels, invalid pixels), (closest, visibility, null BSDF, roulette),
// (lowest failing pixel or INVALID_PIXEL, its depth, capacity failures, validation failure code).
#define LUDUS_REFERENCE_STATUS_WORDS 3
#define LUDUS_REFERENCE_INVALID_PIXEL 0xffffffff

#define LUDUS_REFERENCE_GROUP_WIDTH 64
#define LUDUS_REFERENCE_STACK_SIZE 64

// Per-pixel dispatch status word: query counts in the low two bytes, event flags,
// and the scattering depth of an invalid contribution in the top byte.
#define LUDUS_REFERENCE_QUERY_MASK 0xff
#define LUDUS_REFERENCE_VISIBILITY_SHIFT 8
#define LUDUS_REFERENCE_NULL_FLAG 0x10000
#define LUDUS_REFERENCE_ROULETTE_FLAG 0x20000
#define LUDUS_REFERENCE_INVALID_FLAG 0x40000
#define LUDUS_REFERENCE_COMMITTED_FLAG 0x80000
#define LUDUS_REFERENCE_CAPACITY_FLAG 0x100000
#define LUDUS_REFERENCE_DEPTH_SHIFT 24

// Validation stages mirror ReferenceFailure; host assertions keep the ABI synchronized.
#define LUDUS_REFERENCE_FAILURE_NONE 0
#define LUDUS_REFERENCE_FAILURE_INVALID_HIT 1
#define LUDUS_REFERENCE_FAILURE_INVALID_EMITTER_PDF 2
#define LUDUS_REFERENCE_FAILURE_INVALID_SURFACE_PARAMETERS 3
#define LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE 4
#define LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION 5
#define LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION 6
#define LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT 7
#define LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE 8
#define LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT 9
#define LUDUS_REFERENCE_FAILURE_INVALID_RAY_ORIGIN 10
#define LUDUS_REFERENCE_FAILURE_INVALID_RADIANCE 11
#define LUDUS_REFERENCE_FAILURE_INVALID_ACCUMULATION 12
#define LUDUS_REFERENCE_FAILURE_INVALID_CAMERA_RAY 13
#define LUDUS_REFERENCE_FAILURE_INVALID_SCENE_LAYOUT 14
#define LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED 15
#define LUDUS_REFERENCE_FAILURE_OPTICAL_REGION_CAPACITY 16
#define LUDUS_REFERENCE_FAILURE_OPTICAL_PROPAGATION_CAPACITY 17
#define LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING 18
#define LUDUS_REFERENCE_FAILURE_OPTICAL_INTERFACE 19
