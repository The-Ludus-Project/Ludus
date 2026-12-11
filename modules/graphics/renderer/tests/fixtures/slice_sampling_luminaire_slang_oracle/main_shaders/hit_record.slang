#pragma once
// Per-pixel primary hit record: the first shade pass of this template (the defensive slice-sampling mixture) traces the
// camera ray, writes the record and shades it; the two comparison passes read the record, so all three outputs shade
// the same surface point.
// Thanks to Samuli Laine, Tero Karras and Timo Aila, "Megakernels Considered Harmful: Wavefront
// Path Tracing on GPUs", HPG 2013, https://doi.org/10.1145/2492045.2492060 : their stage split
// motivates generating hits once and shading them in separate kernels. This template has no ray
// queues or compaction.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly
// Approach to Deferred Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ :
// the record stores hit identity (triangle and barycentrics), not shaded attributes.
//
// The `hits` Buffer (GraphBuffer0) holds the engine's primary hit records: PRIMARY_HIT_RECORD_BYTES per
// pixel, written by TraceAndStorePrimaryHit and reloaded by LoadPrimaryHitSurface (primary_hit_record.slang,
// included with the scene interface). A reader rejects a record of another sample.
//
// Random dimensions: every pass draws from explicit addresses through the RayLaunch overloads, never from the automatic
// stream, so the three outputs see the same random values. The table is docs/development/render-graph-authoring.md,
// "Sample a directional luminaire with slice sampling": 0 and 1 jitter the camera ray, 2 chooses the defensive
// mixture's component, 3 and 4 are the slice seed, 5 chooses its root, 6 and 7 are the panel-area sample and 8 chooses
// one of several World luminaires. The single-strategy outputs read only their strategy's dimensions, so they share
// their samples with the mixture.

// Camera ray: subpixel jitter x, y.
static const uint PRIMARY_RANDOM_DIMENSION_FIRST = 0;
static const uint PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;
static const uint MIXTURE_COMPONENT_DIMENSION = PRIMARY_RANDOM_DIMENSION_FIRST + PRIMARY_RANDOM_DIMENSION_COUNT;
static const uint SLICE_SEED_DIMENSION_FIRST = MIXTURE_COMPONENT_DIMENSION + 1;
static const uint SLICE_BRANCH_DIMENSION = SLICE_SEED_DIMENSION_FIRST + 2;
static const uint PANEL_AREA_DIMENSION_FIRST = SLICE_BRANCH_DIMENSION + 1;
// Appended last so that one luminaire keeps the earlier dimensions' samples.
static const uint LUMINAIRE_SELECTION_DIMENSION = PANEL_AREA_DIMENSION_FIRST + 2;
// Shade passes: Fresnel choices of the smooth-glass chain followed from the recorded hit, shared by
// every pass so all of them shade the same final surface.
static const uint SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST = LUMINAIRE_SELECTION_DIMENSION + 1;
