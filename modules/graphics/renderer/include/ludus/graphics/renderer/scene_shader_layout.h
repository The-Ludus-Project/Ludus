/// \file scene_shader_layout.h
/// Shared scene shader revision used by native and Slang consumers.
/// `LUDUS_VISIBILITY_MAX_INSTANCE_COUNT` bounds RGBA8 extraction identities in both languages.
#pragma once

// Logical API revision, independent of native resource byte layout.
#define LUDUS_SCENE_SHADER_INTERFACE_VERSION 1
// RGBA8 visibility stores extraction index + 1 in alpha. Zero clears to background and 255 signals invalid data.
#define LUDUS_VISIBILITY_MAX_INSTANCE_COUNT 254U
// Visible intervals one line visibility query returns (a count, not bytes). The running set of
// occluded intervals holds one fewer; a query that needs more fails. Chosen by the point-line
// PL0 evidence: dense blinds of 24 slats fit with a margin of 8 (design section 4.2).
#define LUDUS_SCENE_LINE_INTERVAL_CAPACITY 32
// Line visibility merge tolerance, as a fraction of the segment (unitless, in [0, 1]). Occluded
// intervals whose gap is at most this merge, and visible intervals no longer than this are
// dropped, so the rule only removes visible length. PL0 dropped at most 2.1e-7 m (section 4.3).
#define LUDUS_SCENE_LINE_INTERVAL_MERGE_TOLERANCE 0.000001
// MakeEdgeHit (scene_edge_hit.slang) bounds each component of a diffraction point's error by this many binary32
// unit roundoffs of |begin| + |end| + |point| in that component, metres. It covers the UTD solver's
// BeginWorld + tangent * along (about 7 roundings) and the projection that checks the point (about 6).
#define LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS 16
// The binary32 unit roundoff, 2^-24, that LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS counts.
#define LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF 5.9604644775390625e-8

// How a surface hit's material was resolved (SceneMaterialKind in scene_shader.slang): the triangle's own slot,
// the default material for an unassigned slot, or the error material for an invalid assignment.
#define LUDUS_SCENE_MATERIAL_KIND_ASSIGNED 0U
#define LUDUS_SCENE_MATERIAL_KIND_DEFAULT 1U
#define LUDUS_SCENE_MATERIAL_KIND_ERROR 2U

// Why an invocation failed, recorded by FailSceneQuery with queries.HasFailed. The renderer counts the pixels
// that latch each reason, so the editor can name the failing check; see
// docs/development/render-graph-scene-shaders.md, "Explain failed pixels". Reasons below
// LUDUS_SCENE_FAILURE_AUTHORED_FIRST are the scene interface's; authored shaders may report their own in
// [LUDUS_SCENE_FAILURE_AUTHORED_FIRST, LUDUS_SCENE_FAILURE_REASON_COUNT).
#define LUDUS_SCENE_FAILURE_UNSPECIFIED 0      // A shader set queries.HasFailed without a reason.
#define LUDUS_SCENE_FAILURE_INVALID_RADIANCE 1 // A sample returned non-finite or negative radiance.
// The package was compiled for another scene interface or kernel, or a triangle-only (v1) query or adapter met a
// non-triangle primitive or query view.
#define LUDUS_SCENE_FAILURE_INTERFACE_VERSION 2
#define LUDUS_SCENE_FAILURE_SURFACE_BUDGET 3    // More surface queries than scene_interface.surface_queries.
#define LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET 4 // More visibility queries than scene_interface.visibility_queries.
#define LUDUS_SCENE_FAILURE_LINE_BUDGET 5       // More line queries than scene_interface.line_queries.
// A ray with a non-unit direction or an invalid distance range, or a visibility ray at an EdgeHit whose contact with
// the edge's faces or with another surface cannot be bounded (scene_edge_visibility.slang).
#define LUDUS_SCENE_FAILURE_INVALID_RAY 6
#define LUDUS_SCENE_FAILURE_TRAVERSAL 7         // The traversal could not finish, such as a full BVH stack.
#define LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED 8  // The invocation's random stream ran out of dimensions.
#define LUDUS_SCENE_FAILURE_INVALID_ARGUMENT 9  // A scene function received an out-of-range or degenerate input.
#define LUDUS_SCENE_FAILURE_LIGHT_SAMPLE 10     // No light could be selected or sampled.
#define LUDUS_SCENE_FAILURE_STORAGE_CAPACITY 11 // A graph storage buffer has fewer entries than the pixels using it.
#define LUDUS_SCENE_FAILURE_STORED_RECORD 12    // Per-pixel data an earlier pass did not write for this pixel or frame.
#define LUDUS_SCENE_FAILURE_SCENE_DATA 13       // An invalid triangle, surface or material from a scene lookup.
#define LUDUS_SCENE_FAILURE_INVALID_WEIGHT 14   // A non-finite or negative sampling weight, probability or PDF.
// Reasons 15 to 30 belong to the layouts that include this header (metropolis_layout.h, photon_layout.h,
// geometry_sampling_layout.h, wave_scene_layout.h, renderer_gpu_preview_layout.h).
// A scene query v2 hit record or interaction from another scene generation, with an unknown representation or
// codec, or with a malformed payload (scene_query.slang), or a stale, edited or incomplete EdgeHit.
#define LUDUS_SCENE_FAILURE_HIT_RECORD 31
#define LUDUS_SCENE_FAILURE_AUTHORED_FIRST 32
#define LUDUS_SCENE_FAILURE_REASON_COUNT 64
