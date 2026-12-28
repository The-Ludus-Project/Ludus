#pragma once

// Private GPU-compute RT1 ABI, shared verbatim by host dispatch/readback and
// renderer_reference.slang. The packed scene and Parameters block reuse the GPU
// preview layout (renderer_gpu_preview_layout.h) followed by a uint4 Band with
// first row, exclusive end row, strand depth and strand pixel offset, then a uint4 LensLayout with the one-based start
// of the optional thin-lens words and three reserved components. Strides count 16-byte words. Update the kernel version
// when changing anything below.
#define LUDUS_REFERENCE_KERNEL_VERSION 26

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

// An optional bounded medium (ReferenceMediumDescription) follows the packed scene words: two header words with the
// absorption and then the scattering per world metre in XYZ, then LUDUS_REFERENCE_MEDIUM_TRIANGLE_WORDS corner words
// per boundary triangle. Parameters Tile.y holds the header's word offset and Tile.z the triangle count; zero
// triangles is vacuum.
// A fixed primary ray uses two scene words (world-space origin and unit direction).
#define LUDUS_REFERENCE_PROBE_RAY_WORDS 2
#define LUDUS_REFERENCE_MEDIUM_HEADER_WORDS 2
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
// Parameters Sampling.z flag selecting ReferenceOpticalConnection::UtdMultipleEdgeDiffraction for optical connections.
#define LUDUS_REFERENCE_UTD_MULTIPLE_EDGE_CONNECTION_FLAG 8192
// Parameters Sampling.z flag selecting ReferenceOpticalLightSampling::WaveTerms for optical captures.
#define LUDUS_REFERENCE_WAVE_LIGHT_SAMPLING_FLAG 16384
// Parameters Sampling.z flag selecting ReferenceOpticalPolarization::Polarimetric for optical captures. Its polarizer
// words follow the packed scene at the one-based word offset in BoundsMaximumWorld.w: the analyzer's unit world axis
// with w one when present, then the light polarizer's, then the ellipticity angles in radians (x the analyzer's, y the
// light polarizer's), then the birefringent plate's unit normal with w one when present, its unit optic axis with w
// its thickness in world metres, and its (ordinary, extraordinary) indices.
#define LUDUS_REFERENCE_POLARIZATION_FLAG 32768
#define LUDUS_REFERENCE_STRAND_FLAG 65536
// Parameters Sampling.z flag selecting ReferenceOpticalPathSampling::BidirectionalLightSubpaths for optical captures.
#define LUDUS_REFERENCE_LIGHT_SUBPATHS_FLAG 131072
// Parameters Sampling.z flag selecting ReferenceOpticalEdgeBoundary::Conducting for the UTD connection operators.
#define LUDUS_REFERENCE_CONDUCTING_EDGE_FLAG 262144
#define LUDUS_REFERENCE_POLARIZATION_WORDS 6
#define LUDUS_REFERENCE_POLARIZATION_ANALYZER_WORD 0
#define LUDUS_REFERENCE_POLARIZATION_LIGHT_WORD 1
#define LUDUS_REFERENCE_POLARIZATION_ELLIPTICITY_WORD 2
#define LUDUS_REFERENCE_POLARIZATION_PLATE_NORMAL_WORD 3
#define LUDUS_REFERENCE_POLARIZATION_PLATE_AXIS_WORD 4
#define LUDUS_REFERENCE_POLARIZATION_PLATE_INDEX_WORD 5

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

// Subsurface scattering of positive-distance Skin materials (renderer-systems.md, "Reference skin subsurface
// scattering"). The skin vertex at `depth` draws its subsurface event from the SUBSURFACE_DIMENSIONS dimensions at
// SUBSURFACE_FIRST + SUBSURFACE_DIMENSIONS * depth, after every light-vertex dimension, in the order of the
// SUBSURFACE_*_SLOT offsets below; slot 7 is reserved. Captures without such a material draw none, so their addresses
// and output are unchanged.
#define LUDUS_REFERENCE_SUBSURFACE_FIRST_DIMENSION                                                                     \
    (LUDUS_REFERENCE_LIGHT_VERTEX_FIRST_DIMENSION + LUDUS_REFERENCE_LIGHT_VERTEX_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH)
#define LUDUS_REFERENCE_SUBSURFACE_DIMENSIONS 8
#define LUDUS_REFERENCE_SUBSURFACE_EVENT_SLOT 0
#define LUDUS_REFERENCE_SUBSURFACE_AXIS_SLOT 1
#define LUDUS_REFERENCE_SUBSURFACE_CHANNEL_SLOT 2
#define LUDUS_REFERENCE_SUBSURFACE_COMPONENT_SLOT 3
#define LUDUS_REFERENCE_SUBSURFACE_RADIUS_SLOT 4
#define LUDUS_REFERENCE_SUBSURFACE_ANGLE_SLOT 5
#define LUDUS_REFERENCE_SUBSURFACE_HIT_SLOT 6
// Distant-light coherence (render-graph-authoring.md, "Distant and environment emission"). An optical connection from a
// directional light or the environment with a positive declared coherence width draws its direction's tilt from the
// two dimensions at COHERENCE_FIRST + COHERENCE_DIMENSIONS * depth + slot, after every subsurface dimension:
// next-event estimation from its NEXT_EVENT slot, a light vertex's light segment from its LIGHT_VERTEX slot and an
// environment relayed through glass from its RELAY slot. Lights without a width draw none, so their addresses and
// output are unchanged.
#define LUDUS_REFERENCE_COHERENCE_FIRST_DIMENSION                                                                      \
    (LUDUS_REFERENCE_SUBSURFACE_FIRST_DIMENSION + LUDUS_REFERENCE_SUBSURFACE_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH)
#define LUDUS_REFERENCE_COHERENCE_DIMENSIONS 6
#define LUDUS_REFERENCE_COHERENCE_NEXT_EVENT_SLOT 0
#define LUDUS_REFERENCE_COHERENCE_LIGHT_VERTEX_SLOT 2
#define LUDUS_REFERENCE_COHERENCE_RELAY_SLOT 4
// Wave-aware light sampling (ReferenceOpticalLightSampling::WaveTerms; render-graph-authoring.md, "Wave-aware light
// sampling"): next-event estimation at the vertex of `depth` draws its rejection trials from the
// LUDUS_WAVE_SAMPLING_DIMENSIONS (wave_sampling_layout.h) dimensions at WAVE_SAMPLING_FIRST + that count * depth, after
// every coherence dimension. Trial 0 reuses the classical light point's own dimensions.
#define LUDUS_REFERENCE_WAVE_SAMPLING_FIRST_DIMENSION                                                                  \
    (LUDUS_REFERENCE_COHERENCE_FIRST_DIMENSION + LUDUS_REFERENCE_COHERENCE_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH)
// ReferenceOpticalPathSampling::BidirectionalLightSubpaths: the light subpath of the camera vertex at `depth` draws the
// scattering of its surface vertex `vertex` (zero for the light ray's first surface) from the LIGHT_SUBPATH_DIMENSIONS
// dimensions at LIGHT_SUBPATH_FIRST + (depth * MAX_DEPTH + vertex) * LIGHT_SUBPATH_DIMENSIONS, after every wave
// sampling dimension, in the order of the LIGHT_SUBPATH_*_SLOT offsets below. Its light endpoint keeps the light-vertex
// dimensions. Other captures draw none, so their addresses and output are unchanged.
#define LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_DIMENSION                                                                  \
    (LUDUS_REFERENCE_WAVE_SAMPLING_FIRST_DIMENSION + LUDUS_WAVE_SAMPLING_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH)
#define LUDUS_REFERENCE_LIGHT_SUBPATH_DIMENSIONS 3
#define LUDUS_REFERENCE_LIGHT_SUBPATH_LOBE_SLOT 0
#define LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_SLOT 1
#define LUDUS_REFERENCE_LIGHT_SUBPATH_SECOND_SLOT 2
// Single scattering in a medium (renderer-systems.md, "Homogeneous single-scattering medium reference"): the scattering
// event of the segment that ends at the vertex of `depth` draws from the MEDIUM_DIMENSIONS dimensions at MEDIUM_FIRST +
// MEDIUM_DIMENSIONS * depth, after every light subpath dimension: its distance, its light's selection and emissive
// triangle, the light's incident point or direction, a directional disk's direction and, under
// ReferenceLightSampling::SeparateDirectional, the directional light. Media without scattering draw none, so their
// addresses and output are unchanged.
#define LUDUS_REFERENCE_MEDIUM_FIRST_DIMENSION                                                                         \
    (LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_DIMENSION +                                                                   \
     LUDUS_REFERENCE_LIGHT_SUBPATH_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH * LUDUS_REFERENCE_MAX_DEPTH)
#define LUDUS_REFERENCE_MEDIUM_DIMENSIONS 8
#define LUDUS_REFERENCE_MEDIUM_DISTANCE_SLOT 0
#define LUDUS_REFERENCE_MEDIUM_SELECTION_SLOT 1
#define LUDUS_REFERENCE_MEDIUM_EMITTER_SLOT 2
#define LUDUS_REFERENCE_MEDIUM_INCIDENT_FIRST_SLOT 3
#define LUDUS_REFERENCE_MEDIUM_INCIDENT_SECOND_SLOT 4
#define LUDUS_REFERENCE_MEDIUM_DISK_FIRST_SLOT 5
#define LUDUS_REFERENCE_MEDIUM_DIRECTIONAL_SLOT 7
// Thin lens (ReferenceThinLens; renderer-systems.md, "Thin-lens camera rays"): a camera ray draws its aperture point
// from the two dimensions at LENS_FIRST, after every medium dimension. A pinhole draws none, so its addresses and
// output are unchanged.
#define LUDUS_REFERENCE_LENS_FIRST_DIMENSION                                                                           \
    (LUDUS_REFERENCE_MEDIUM_FIRST_DIMENSION + LUDUS_REFERENCE_MEDIUM_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH)
#define LUDUS_REFERENCE_LENS_DIMENSIONS 2
// LensLayout.x holds the one-based word offset of the lens words after the packed scene; zero is a pinhole. AXIS_X: the
// unit world axis of the first blade vertex, with the aperture radius in world units in w. AXIS_Y: the axis completing
// the aperture plane, with the reciprocal focus distance (zero at infinity) in w. FORWARD: the unit view axis, with the
// blade count (zero for a circle) in w.
#define LUDUS_REFERENCE_LENS_WORDS 3
#define LUDUS_REFERENCE_LENS_AXIS_X_WORD 0
#define LUDUS_REFERENCE_LENS_AXIS_Y_WORD 1
#define LUDUS_REFERENCE_LENS_FORWARD_WORD 2
// Probability that a skin vertex scatters below its surface; the remainder takes the surface lobes.
#define LUDUS_REFERENCE_SUBSURFACE_EVENT_PROBABILITY 0.5
// Probabilities of probing along the entry frame's normal and along each of its two tangents.
#define LUDUS_REFERENCE_SUBSURFACE_NORMAL_AXIS_PROBABILITY 0.5
#define LUDUS_REFERENCE_SUBSURFACE_TANGENT_AXIS_PROBABILITY 0.25
// Each channel's profile is truncated at RADIUS_SCALE scattering distances and renormalized. Within that radius the
// near and far exponential components of the normalized diffusion profile keep 1 - exp(-RADIUS_SCALE) and
// 1 - exp(-RADIUS_SCALE / 3) of their energy (the CAPTURED constants), so the profile keeps
// NEAR_WEIGHT * NEAR_CAPTURED + (1 - NEAR_WEIGHT) * FAR_CAPTURED = 0.99905 of its own.
#define LUDUS_REFERENCE_SUBSURFACE_RADIUS_SCALE 20
#define LUDUS_REFERENCE_SUBSURFACE_NEAR_CAPTURED 0.99999999793885
#define LUDUS_REFERENCE_SUBSURFACE_FAR_CAPTURED 0.99872736620
// Weight of the near component (rate 1 / d) in the normalized profile; the far component (rate 1 / 3d) has the rest.
#define LUDUS_REFERENCE_SUBSURFACE_NEAR_WEIGHT 0.25
// Finite-slab correction. Thickness is measured along the entry's inward geometric normal and normalized by the
// largest RGB diffusion distance. Probe offsets ignore intersections below MIN_SCALE in these units. SOLID_SCALE
// ends the thickness probe and the smooth return to the original half-space profile, begun at THIN_SCALE. Orientation
// restricts the thickness measurement to a back-facing boundary.
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_MIN_SCALE 0.0001f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_THIN_SCALE 6.0f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_SOLID_SCALE 8.0f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_NORMAL_COSINE 0.5f
// Effective optical depth per normalized thickness.
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_OPTICAL_DEPTH_SCALE 8.0f
// Base colour A is the half-space's diffuse albedo. The matching index-matched medium has the single-scattering albedo
// alpha whose axial radiance factor alpha H(1)^2 / 8 is (1 - F0) A. ALBEDO_SCALE is 8 (1 - F0) with F0 = 0.04, and
// CONSERVATIVE_H is Chandrasekhar's H(1) at alpha = 1. ABSORPTION_CORRECTION corrects sqrt(1 - alpha) after the closed
// form inversion to within 0.6 % of the exact root.
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_ALBEDO_SCALE 7.68f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_CONSERVATIVE_H 2.90781f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_ABSORPTION_CORRECTION 0.1f
// Fit of the plane-parallel reflected and transmitted fractions of A, renderer-systems.md, "Finite-slab correction".
// scripts/python/skin_slab_fit.py holds the comparator, the calibration cells and the fit. The internal decay rate per
// optical depth is k = min(1, s sqrt(3 - s^2 (DECAY_BASE + DECAY_SLOPE s^2))) for s = sqrt(1 - alpha), and
// exp(-INTERNAL_REFLECTION_RATE s) is the fraction that both faces return. The other rates and amplitudes are
// polynomials in k.
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_DECAY_BASE 4.1f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_DECAY_SLOPE (-2.905f)
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_INTERNAL_REFLECTION_RATE 5.204f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_MINIMUM 0.05f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_BASE 0.808f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSIENT_SLOPE (-0.309f)
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_BASE 3.452f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_SLOPE (-1.984f)
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_TRANSMITTANCE_CURVE 1.131f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_BASE 4.016f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_SLOPE (-3.715f)
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTANCE_CURVE 3.384f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_BASE 1.777f
#define LUDUS_REFERENCE_SUBSURFACE_SLAB_REFLECTION_RATE_SLOPE 0.272f
// The exit lobe's Fresnel factor reads the entry view rotated into the exit's frame by the smallest rotation between
// the two oriented geometric normals. Below this value of 1 + cos(angle between them), the normals count as opposed and
// the rotation is a half turn about the entry frame's first tangent.
#define LUDUS_REFERENCE_SUBSURFACE_OPPOSED_NORMAL_TOLERANCE 1e-4
// Subsurface block after the packed scene words, at the one-based word offset in BoundsMinimumWorld.w (zero
// without positive-distance skin): one word per instance holding its RGB scattering distance in world metres (zero
// for any other material), then each triangle's region identity, four per word in triangle order. Triangles of one
// region belong to one positive-distance skin instance and connect through bit-identical corner positions;
// SUBSURFACE_NO_REGION marks every other triangle.
#define LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD 4
#define LUDUS_REFERENCE_SUBSURFACE_NO_REGION 0xffffffff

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
// Strand kernels append the next ray, throughput and identity to the two sum planes.
#define LUDUS_REFERENCE_STRAND_CONTINUATION_WORDS 3

// Status words written by the reduction pass: (minimum samples, maximum samples,
// committed pixels, invalid pixels), (closest, visibility, null BSDF, roulette),
// (lowest failing pixel or INVALID_PIXEL, its depth, capacity failures, validation failure code),
// (samples that lost a delta light behind solid glass, three reserved zeros).
#define LUDUS_REFERENCE_STATUS_WORDS 4
#define LUDUS_REFERENCE_INVALID_PIXEL 0xffffffff

// Most dielectric triangles that one shadow segment of a delta light crosses; later ones block it as solid glass does.
// This many index-1.5 panes at normal incidence transmit 0.6 % of the light.
#define LUDUS_REFERENCE_MAX_SHADOW_INTERFACES 64

// A visibility ray toward a point on a surface ends at this unitless fraction of its length, 1 - 2^-20. The remainder
// is 16 units of binary32 roundoff (2^-24): a hit distance and the segment's length round about 13 times between them,
// each relative to the length, so the surface that holds the endpoint does not occlude it. An occluder within that
// remainder (2.9 micrometres at 3 m) is ignored with it. See renderer-systems.md, "Exclude a shadow ray's own
// endpoint".
#define LUDUS_REFERENCE_SURFACE_ENDPOINT_FRACTION 0.99999904632568359375f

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
// Solid glass blocked a delta light of the sample (ReferenceCaptureInfo::GlassBlockedLightSamples).
#define LUDUS_REFERENCE_GLASS_BLOCKED_FLAG 0x200000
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
