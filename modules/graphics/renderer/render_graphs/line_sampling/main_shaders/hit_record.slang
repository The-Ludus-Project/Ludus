#pragma once
// Per-pixel primary hit record: the primary-hits pass of this template writes it and its two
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
// RayLaunch address overloads, so neither depends on the other's automatic stream.

// Primary pass: subpixel jitter x, y.
static const uint PRIMARY_RANDOM_DIMENSION_FIRST = 0;
static const uint PRIMARY_RANDOM_DIMENSION_COUNT = PRIMARY_HIT_RANDOM_DIMENSION_COUNT;
// Shade passes, both with one layout (the line U entries of the point-and-line layout): light
// selection, the three SampleIncidentLight shape coordinates that place the chord, then the position
// along the chord's visible intervals. shadeVisibleFraction reads the first four only, so both
// passes build the same chord for each sample.
static const uint SHADE_RANDOM_DIMENSION_FIRST = PRIMARY_RANDOM_DIMENSION_FIRST + PRIMARY_RANDOM_DIMENSION_COUNT;
static const uint SHADE_RANDOM_DIMENSION_COUNT = 5;
static const uint SHADE_LINE_U_DIMENSION_FIRST = SHADE_RANDOM_DIMENSION_FIRST;
static const uint SHADE_LINE_U_POSITION_DIMENSION = SHADE_LINE_U_DIMENSION_FIRST + 4;
// Shade passes: Fresnel choices of the smooth-glass chain followed from the recorded hit, shared by
// both passes so they shade the same final surface.
static const uint SPECULAR_CHAIN_RANDOM_DIMENSION_FIRST = SHADE_RANDOM_DIMENSION_FIRST + SHADE_RANDOM_DIMENSION_COUNT;
