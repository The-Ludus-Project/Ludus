#pragma once
// Per-pixel primary hit record: the primary-hits pass of this template writes it and its three
// shade passes read it.
// Thanks to Samuli Laine, Tero Karras and Timo Aila, "Megakernels Considered Harmful: Wavefront
// Path Tracing on GPUs", HPG 2013, https://doi.org/10.1145/2492045.2492060 : their stage split
// motivates generating hits and shading them in separate kernels. This template stops at two
// passes over every pixel; it has no ray queues or compaction.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly
// Approach to Deferred Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ :
// the record stores hit identity (triangle and barycentrics), not shaded attributes.
//
// The `hits` Buffer (GraphBuffer0) holds the engine's primary hit records: PRIMARY_HIT_RECORD_BYTES per
// pixel, written by TraceAndStorePrimaryHit and reloaded by LoadPrimaryHitSurface (primary_hit_record.slang,
// included with the scene interface). A reader rejects a record of another sample.
//
// Random dimensions: each pass draws from its own explicit, disjoint range through the
// RayLaunch address overloads, so neither depends on the other's automatic stream. The table is
// docs/architecture/many-area-light-sampling-reference-review.md, "Template: ris-projected-solid-angle".
// Dimensions 2 to 8 keep the veach-guibas-mis meanings, so analytic, environment and BSDF draws are
// paired across the two templates. Ranges are sized for the settings' maximums, so changing
// RIS_CANDIDATE_COUNT or RIS_NORMALIZATION_CANDIDATE_COUNT never renumbers a dimension.

// Primary pass: subpixel jitter x, y.
static const uint PRIMARY_RANDOM_DIMENSION_FIRST = 0;
static const uint PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;
// Shade passes, all three with one layout. First the veach-guibas-mis range: light category
// selection, the three SampleIncidentLight shape coordinates, then the three SampleStandardBsdf
// coordinates (lobe, radius, angle).
static const uint SHADE_RANDOM_DIMENSION_FIRST = PRIMARY_RANDOM_DIMENSION_FIRST + PRIMARY_RANDOM_DIMENSION_COUNT;
static const uint SHADE_LIGHT_SELECTION_DIMENSION = SHADE_RANDOM_DIMENSION_FIRST;
static const uint SHADE_LIGHT_SHAPE_DIMENSION_FIRST = SHADE_LIGHT_SELECTION_DIMENSION + 1;
static const uint SHADE_BSDF_DIMENSION_FIRST = SHADE_LIGHT_SHAPE_DIMENSION_FIRST + 3;
// Then the selected triangle's two light techniques: the diffuse projected-solid-angle direction
// omega_0 (9 and 10; 11 is reserved) and the LTC direction omega_1 (12 and 13; 14 and 15 are reserved).
static const uint SHADE_DIFFUSE_TECHNIQUE_DIMENSION_FIRST = SHADE_BSDF_DIMENSION_FIRST + 3;
static const uint SHADE_SPECULAR_TECHNIQUE_DIMENSION_FIRST = SHADE_DIFFUSE_TECHNIQUE_DIMENSION_FIRST + 3;
// Candidate i of the reservoir draws its power-CDF ticket at FIRST + 2i and its reservoir ticket at
// FIRST + 2i + 1, for i below RIS_MAX_CANDIDATE_COUNT (16 to 79).
static const uint RIS_MAX_CANDIDATE_COUNT = 32;
static const uint RIS_CANDIDATE_DIMENSION_FIRST = SHADE_SPECULAR_TECHNIQUE_DIMENSION_FIRST + 4;
static const uint RIS_DIMENSIONS_PER_CANDIDATE = 2;
// Normalization candidate k draws its power-CDF ticket at FIRST + k, for k below
// RIS_MAX_NORMALIZATION_CANDIDATE_COUNT (80 to 95).
static const uint RIS_MAX_NORMALIZATION_CANDIDATE_COUNT = 16;
static const uint RIS_NORMALIZATION_DIMENSION_FIRST =
    RIS_CANDIDATE_DIMENSION_FIRST + RIS_MAX_CANDIDATE_COUNT * RIS_DIMENSIONS_PER_CANDIDATE;
static const uint SHADE_RANDOM_DIMENSION_COUNT =
    RIS_NORMALIZATION_DIMENSION_FIRST + RIS_MAX_NORMALIZATION_CANDIDATE_COUNT - SHADE_RANDOM_DIMENSION_FIRST;
// Shade passes: Fresnel choices of the smooth-glass chain followed from the recorded hit, shared by
// every pass so all of them shade the same final surface.
static const uint SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST = SHADE_RANDOM_DIMENSION_FIRST + SHADE_RANDOM_DIMENSION_COUNT;
