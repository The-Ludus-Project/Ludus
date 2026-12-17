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
// SceneContext.Representations bits: the representations a pass's query view admits. A v1 (triangle-only)
// query rejects a view with any bit outside LUDUS_SCENE_REPRESENTATION_TRIANGLES.
#define LUDUS_SCENE_REPRESENTATION_TRIANGLES 1U

// Hit record codecs: how the payload words reconstruct an interaction. A miss or failure uses NONE.
#define LUDUS_SCENE_HIT_CODEC_NONE 0U
#define LUDUS_SCENE_HIT_CODEC_TRIANGLE 1U
// Revision of the record layout below; zero marks memory no producer wrote.
#define LUDUS_SCENE_HIT_RECORD_REVISION 1U
// uint4 words in one record and its size in bytes.
#define LUDUS_SCENE_HIT_RECORD_WORDS 3U
#define LUDUS_SCENE_HIT_RECORD_BYTES 48U
// 32-bit payload words the v2 profile admits, and the words the triangle codec uses (two barycentrics).
#define LUDUS_SCENE_HIT_PAYLOAD_CAPACITY 4U
#define LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS 2U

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
