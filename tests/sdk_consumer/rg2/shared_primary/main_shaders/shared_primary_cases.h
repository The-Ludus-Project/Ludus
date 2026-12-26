#pragma once
// Shared primary interactions fixture (issue 3687), shared by Slang programs and C++ parity tests.
// +Z is up, cameras look along +Y.
//
//   floor      opaque mesh quad in z = 0, facing +Z, source FLOOR
//   wall_back  opaque mesh quad in y = 8, facing -Y, source WALL_BACK
//   mirror     opaque smooth conductor quad at x = -2.5, y = 2.0, z = 1.5, facing toward +X/+Y (reflects to off-camera)
//   tie_mesh   opaque mesh quad in y = 6, facing -Y, source TIE_MESH (coincident with tie_plane_low/high)
//   mask       alpha-masked mesh quad at x = [0.5, 2.5], y = 1.5, z = [0.5, 2.5]; left half discarded, right half solid
//   sphere     analytic sphere radius 0.6 around (0.0, 3.0, 1.2) — foreground to wall_back, behind mesh_front
//   front_quad opaque mesh quad at x = [-0.4, 0.4], y = 2.0, z = [1.0, 1.8] — foreground to sphere
//   offscreen  analytic sphere radius 1.2 around (-6.0, -4.0, 1.5) — off-camera mirror target and shadow caster
//   lamp       emissive quad at z = 6.0 above the room
//   field      rounded distance-field box around (0.4, 2.6, 1.8): partly behind mesh_front, before the sphere and the
//              wall (issue 3686). Only the distance-field section submits it.

#define SHARED_PRIMARY_WIDTH 96
#define SHARED_PRIMARY_HEIGHT 64
#define SHARED_PRIMARY_PIXEL_COUNT (SHARED_PRIMARY_WIDTH * SHARED_PRIMARY_HEIGHT)

#define SHARED_PRIMARY_VERTICES 4
#define SHARED_PRIMARY_CAMERA_DIMENSIONS 2
#define SHARED_PRIMARY_LIGHT_SHAPE_OFFSET 1
#define SHARED_PRIMARY_CONTINUATION_OFFSET 4
#define SHARED_PRIMARY_VERTEX_DIMENSIONS 7

#define SHARED_PRIMARY_MAXIMUM_DISTANCE 1000.0
#define SHARED_PRIMARY_NO_FAILURE 0xffffffffU
#define SHARED_PRIMARY_KIND_SHIFT 28

// Source identities of the World instances (ordered to test ties in both directions).
#define SHARED_PRIMARY_SOURCE_TIE_LOW 40
#define SHARED_PRIMARY_SOURCE_FLOOR 41
#define SHARED_PRIMARY_SOURCE_WALL_BACK 42
#define SHARED_PRIMARY_SOURCE_MIRROR 43
#define SHARED_PRIMARY_SOURCE_FRONT_QUAD 44
#define SHARED_PRIMARY_SOURCE_MASK 45
#define SHARED_PRIMARY_SOURCE_SPHERE 46
#define SHARED_PRIMARY_SOURCE_TIE_MESH 47
#define SHARED_PRIMARY_SOURCE_TIE_HIGH 48
#define SHARED_PRIMARY_SOURCE_OFFSCREEN 49
#define SHARED_PRIMARY_SOURCE_LAMP 50
#define SHARED_PRIMARY_SOURCE_FIELD 51

// Structured probe case indices (run on GPU and checked against CPU oracle and RayOnly control).
#define SHARED_PRIMARY_CASE_MESH_FRONT 0
#define SHARED_PRIMARY_CASE_SPHERE_FRONT 1
#define SHARED_PRIMARY_CASE_PLANE_FRONT 2
#define SHARED_PRIMARY_CASE_TIE_ANALYTIC 3
#define SHARED_PRIMARY_CASE_TIE_MESH 4
#define SHARED_PRIMARY_CASE_CUTOUT_COVERED 5
#define SHARED_PRIMARY_CASE_CUTOUT_HOLE 6
#define SHARED_PRIMARY_CASE_BACKGROUND_MISS 7
#define SHARED_PRIMARY_CASE_BACKGROUND_SPHERE 8
#define SHARED_PRIMARY_CASE_NEAR_CLIP 9
#define SHARED_PRIMARY_CASE_JITTER_ROUTE 10
#define SHARED_PRIMARY_CASE_THIN_LENS_ROUTE 11
#define SHARED_PRIMARY_CASE_SHUTTER_ROUTE 12
#define SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN 13
#define SHARED_PRIMARY_CASE_SHADOW_OFFSCREEN 14
#define SHARED_PRIMARY_CASE_RECORD_ROUNDTRIP 15
#define SHARED_PRIMARY_CASE_COUNT 16

// Mask cutout threshold in mesh-local X (matches the 2x1 alpha texture boundary at u = 0.5).
#define SHARED_PRIMARY_MASK_THRESHOLD 0.0
