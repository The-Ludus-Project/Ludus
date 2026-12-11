#pragma once
// Per-pixel primary hit record: the first shade pass of this template (clamped optimal MIS) traces the camera ray,
// writes the record and shades it; the three comparison passes read the record, so all four outputs shade the same
// surface point.
// Thanks to Samuli Laine, Tero Karras and Timo Aila, "Megakernels Considered Harmful: Wavefront
// Path Tracing on GPUs", HPG 2013, https://doi.org/10.1145/2492045.2492060 : their stage split
// motivates generating hits once and shading them in separate kernels. This template has no ray
// queues or compaction.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly
// Approach to Deferred Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ :
// the record stores hit identity (triangle and barycentrics), not shaded attributes. Peters' renderer is also a
// deferred renderer with a visibility buffer (Peters 2021, section 6.1).
//
// The `hits` Buffer (GraphBuffer0) holds the engine's primary hit records: PRIMARY_HIT_RECORD_BYTES per
// pixel, written by TraceAndStorePrimaryHit and reloaded by LoadPrimaryHitSurface (primary_hit_record.slang,
// included with the scene interface). A reader rejects a record of another sample.
//
// Random dimensions: every pass draws from explicit addresses through the RayLaunch overloads, never from the
// automatic stream, so the four outputs see the same random values. The table is
// docs/development/render-graph-authoring.md, "Compare BRDF importance sampling for polygonal lights":
// 0 and 1 jitter the camera ray. Emissive triangle k, in GetEmitter/GetEmitterTriangle order, draws its projected
// solid angle sample omega_0 at 2 + 4k and 3 + 4k and its LTC sample omega_1 at 4 + 4k and 5 + 4k, for k below
// MAX_LIGHT_SAMPLE_SLOTS. The single-technique outputs read only their technique's pair, so they share their
// samples with both MIS outputs.

// Camera ray: subpixel jitter x, y.
static const uint PRIMARY_RANDOM_DIMENSION_FIRST = 0;
static const uint PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;
// Other light kinds take one slot each after the emissive triangles, with incident dimensions owned by the shared
// sampler. The comparison reserves two shadow rays per emissive triangle and one per other light. The linked visibility
// budget and the fixed random layout are checked in ShadeSceneLights.
static const uint SHADOW_QUERIES_PER_MIS_LIGHT = 2;
static const uint MAX_LIGHT_SAMPLE_SLOTS = 128;
static const uint POLYGONAL_LIGHT_DIMENSION_FIRST = PRIMARY_RANDOM_DIMENSION_FIRST + PRIMARY_RANDOM_DIMENSION_COUNT;
static const uint POLYGONAL_LIGHT_DIMENSIONS_PER_LIGHT = 4;
// Offsets within one light's four dimensions.
static const uint PROJECTED_SOLID_ANGLE_SAMPLE_DIMENSION_OFFSET = 0;
static const uint LTC_SAMPLE_DIMENSION_OFFSET = 2;
static const uint SHADE_RANDOM_DIMENSION_COUNT = MAX_LIGHT_SAMPLE_SLOTS * POLYGONAL_LIGHT_DIMENSIONS_PER_LIGHT;
// Shade passes: Fresnel choices of the smooth-glass chain followed from the recorded hit, shared by
// every pass so all of them shade the same final surface.
static const uint SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST =
    POLYGONAL_LIGHT_DIMENSION_FIRST + SHADE_RANDOM_DIMENSION_COUNT;
