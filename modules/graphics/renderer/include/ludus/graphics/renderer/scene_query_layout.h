/// \file scene_query_layout.h
/// Scene query interface v2: primitive representation tags and the 48-byte hit record codec,
/// shared by native consumers and scene_query.slang. The contract is the "Mixed geometry queries" section of
/// docs/architecture/shared-scene-shader-contract.md.
#pragma once

// Logical revision of the v2 query operations. It is independent of LUDUS_SCENE_SHADER_INTERFACE_VERSION
// (the v1 scene interface, which a v2 query still requires), of the hit record revision and of the
// render-graph package reader.
#define LUDUS_SCENE_QUERY_API_VERSION 2

// Representation tags of a ScenePrimitive. Zero names no primitive: a miss, a failure or an unwritten record.
#define LUDUS_SCENE_PRIMITIVE_KIND_NONE 0U
#define LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE 1U
// Analytic surfaces (AnalyticSurfaceKind): the unit sphere, the unbounded plane z = 0 and the half-plane z = 0, x >= 0
// of a shape's local space.
#define LUDUS_SCENE_PRIMITIVE_KIND_SPHERE 2U
#define LUDUS_SCENE_PRIMITIVE_KIND_PLANE 3U
// One occupied cell, indexed X fastest within the grid instance.
#define LUDUS_SCENE_PRIMITIVE_KIND_VOXEL 4U
#define LUDUS_SCENE_PRIMITIVE_KIND_HALF_PLANE 5U
// A bounded signed-distance field (BoundedField), marched within a finite step budget.
#define LUDUS_SCENE_PRIMITIVE_KIND_FIELD 6U
// An analytic plane z = 0 outside its openings, open intervals of local x (AnalyticSurface::Mask).
#define LUDUS_SCENE_PRIMITIVE_KIND_PLANAR_MASK 7U

// Logical revision of the planar mask and detector frame operations: GetSceneScreenEdge, IsSceneScreenSegmentBlocked
// (scene_analytic.lusl), GetSceneDetectorCellFootprint, TryIntersectSceneDetectorPlane and TryFindSceneDetectorCell
// (scene_detector.lusl). A shader can test the macro to build against an SDK without them.
// Version 2 adds closed contours, IsSceneScreenOpen and GetSceneContourEdge.
#define LUDUS_SCENE_PLANAR_MASK_API_VERSION 2

// Grid descriptor in float4 words, followed by packed groups of four node indices.
#define LUDUS_VOXEL_GRID_WORDS 6U
// The inverse transform has one row for each local axis. Faces have two signs per axis.
#define LUDUS_VOXEL_AXES 3U
// Origin in metres and first packed palette surface.
#define LUDUS_VOXEL_ORIGIN_WORD 3U
// Grid dimensions in cells and relative offset to node storage.
#define LUDUS_VOXEL_SIZE_WORD 4U
// Source identity, low then high.
#define LUDUS_VOXEL_SOURCE_WORD 5U
// Nodes below this value are palette indices. Larger nodes encode relative child offsets (legacy untagged layout).
#define LUDUS_VOXEL_CHILD_BASE 65536U
// Tagged 32-bit voxel node encoding (V3): bits [0, 2) hold the node kind; empty nodes store six 5-bit
// directional empty-node bounds (-X, +X, -Y, +Y, -Z, +Z) in bits [2, 32). Zero bound bits mean "this node only".
#define LUDUS_VOXEL_NODE_TAG_BITS 2U
#define LUDUS_VOXEL_NODE_TAG_MASK 3U
#define LUDUS_VOXEL_NODE_TAG_EMPTY 0U
#define LUDUS_VOXEL_NODE_TAG_UNIFORM 1U
#define LUDUS_VOXEL_NODE_TAG_MIXED 2U
#define LUDUS_VOXEL_BOUND_BITS 5U
#define LUDUS_VOXEL_BOUND_MASK 31U
// Child count per axis in a mixed chunk or block.
#define LUDUS_VOXEL_EDGE 4U
// Scalar node entries in each float4.
#define LUDUS_VOXEL_LANES 4U
// Component of the voxel directory's first word (count, first instance, detector offset) that holds the relative offset
// of the field directory; zero for a scene without fields. LUDUS_DETECTOR_DIRECTORY_COMPONENT holds the detector's. The
// field directory starts with its own count and first instance.
#define LUDUS_FIELD_DIRECTORY_COMPONENT 3U

// Field descriptor in float4 words: three rows of the linear world-to-field map with the half extents in w, three rows
// of the field-to-world map with the world origin in w, then the scalar and identity words below.
#define LUDUS_FIELD_WORDS 9U
#define LUDUS_FIELD_TO_WORLD_WORD 3U
// Corner radius, base convergence tolerance in field units, world length bound of a unit field vector, step budget.
#define LUDUS_FIELD_MARCH_WORD 6U
// Source identity low then high, material table index, index in the submitted material table.
#define LUDUS_FIELD_SOURCE_WORD 7U
// Material kind; the other components are zero.
#define LUDUS_FIELD_MATERIAL_KIND_WORD 8U
// A march converges where the field is below this many metres, or below its rounding bound if that is larger.
#define LUDUS_FIELD_TOLERANCE_WORLD 0.00001F
// Rounding bound of a binary32 field evaluation, relative to the coordinates that enter it.
#define LUDUS_FIELD_RELATIVE_ROUNDING 0.000001F
// Half width, in base tolerances, of the symmetric difference that must confirm a reconstructed normal.
#define LUDUS_FIELD_NORMAL_PROBE_TOLERANCES 4.0F

// SceneContext.Representations bits: the representations a pass's query view admits. A v1 (triangle-only)
// query rejects a view with any other bit, and a v2 query rejects a bit none of the kernel's providers serves.
#define LUDUS_SCENE_REPRESENTATION_TRIANGLES 1U
// Analytic spheres, unbounded planes, half-planes and planar masks, admitted by the package's "Analytic" scene query
// provider.
#define LUDUS_SCENE_REPRESENTATION_ANALYTIC 2U
// Voxel provider bit of the scene query view.
#define LUDUS_SCENE_REPRESENTATION_VOXEL 4U
// Bounded fields, admitted by the package's "Field" scene query provider.
#define LUDUS_SCENE_REPRESENTATION_FIELD 8U

// Hit record codecs: how the payload words reconstruct an interaction. A miss or failure uses NONE.
#define LUDUS_SCENE_HIT_CODEC_NONE 0U
#define LUDUS_SCENE_HIT_CODEC_TRIANGLE 1U
#define LUDUS_SCENE_HIT_CODEC_SPHERE 2U
#define LUDUS_SCENE_HIT_CODEC_PLANE 3U
// Cell coordinates and entered face in VoxelFace order.
#define LUDUS_SCENE_HIT_CODEC_VOXEL 4U
#define LUDUS_SCENE_HIT_CODEC_HALF_PLANE 5U
// Position in the field's local space, in field units.
#define LUDUS_SCENE_HIT_CODEC_FIELD 6U
#define LUDUS_SCENE_HIT_CODEC_PLANAR_MASK 7U
// Revision of the record layout below; zero marks memory no producer wrote.
#define LUDUS_SCENE_HIT_RECORD_REVISION 1U
// uint4 words in one record and its size in bytes.
#define LUDUS_SCENE_HIT_RECORD_WORDS 3U
#define LUDUS_SCENE_HIT_RECORD_BYTES 48U
// 32-bit payload words the v2 profile admits, and the words each codec uses: two barycentrics, a sphere's unit
// local position, or the local x and y on a plane, half-plane or planar mask.
#define LUDUS_SCENE_HIT_PAYLOAD_CAPACITY 4U
#define LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS 2U
#define LUDUS_SCENE_HIT_SPHERE_PAYLOAD_WORDS 3U
#define LUDUS_SCENE_HIT_PLANE_PAYLOAD_WORDS 2U
// Three coordinates and one face tag.
#define LUDUS_SCENE_HIT_VOXEL_PAYLOAD_WORDS 4U
// Local x, y and z.
#define LUDUS_SCENE_HIT_FIELD_PAYLOAD_WORDS 3U

// Record word 0 (Header): x = header bits, y/z = scene generation low/high, w = sample index.
// Record word 1 (Identity): x = slot, y = instance index, z = representation-local primitive, w = asuint(distance).
// Record word 2 (Payload): codec payload words; unused words are zero.
// Header bits: [0, 8) record revision, [8, 10) SceneQuery result, [16, 24) codec,
// [24, 27) payload word count, [27] front face, [28, 32) the producing view's representation bits.
// Bits [10, 16) are zero.
#define LUDUS_SCENE_HIT_HEADER_REVISION_MASK 0xffU
#define LUDUS_SCENE_HIT_HEADER_RESULT_SHIFT 8U
#define LUDUS_SCENE_HIT_HEADER_RESULT_MASK 0x3U
#define LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT 16U
#define LUDUS_SCENE_HIT_HEADER_CODEC_MASK 0xffU
#define LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT 24U
#define LUDUS_SCENE_HIT_HEADER_PAYLOAD_MASK 0x7U
#define LUDUS_SCENE_HIT_HEADER_FRONT_FACE 0x08000000U
#define LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT 28U
#define LUDUS_SCENE_HIT_HEADER_VIEW_MASK 0xfU
#define LUDUS_SCENE_HIT_HEADER_RESERVED_BITS 0x0000fc00U
