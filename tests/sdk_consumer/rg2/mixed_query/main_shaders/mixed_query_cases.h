#pragma once
// Mixed mesh, analytic sphere, unbounded plane and half-plane fixture (issue 3684), shared by its Slang programs and by
// render_graph_mixed_query_tests.cpp. mixed_query_scene.h builds the scene; +Z is up and the path cameras look along
// +Y.
//
//   floor      plane z = 0, front +Z, source FLOOR, and an exact duplicate with a higher source, submitted first
//   back       plane y = 8, front -Y, source BACK
//   sphere     radius 1 around (0, 2, 1)
//   ellipsoid  mirrored: semi-axes 1, 0.75, 0.5 around (3, 2, 0.5), local X reversed
//   occluder   radius 2 around (0, -20, 6): behind every camera, between the directional light and the origin
//   half       half-plane x = 20 above its edge z = 2, front -X, source HALF: outside every camera's view
//   mask       alpha-masked mesh in y = -2: a covered triangle around x = -2 and a hole triangle around x = 2.5
//   ties       two mesh quads in y = 8, coincident with back: one with a higher source than back, one with a lower
//   lamp       emissive quad z = 6 above the sphere

#define MIXED_QUERY_CASE_SPHERE_OUTSIDE 0    // closest: the sphere from outside
#define MIXED_QUERY_CASE_SPHERE_INSIDE 1     // closest: the sphere from its centre, back face
#define MIXED_QUERY_CASE_SPHERE_FAR_SIDE 2   // closest: the near bound past the sphere's near side
#define MIXED_QUERY_CASE_SPHERE_INCLUSIVE 3  // closest: the far bound equals the hit distance
#define MIXED_QUERY_CASE_SPHERE_BELOW 4      // closest: the far bound one ulp below it
#define MIXED_QUERY_CASE_PLANE 5             // closest: past the sphere to the back plane
#define MIXED_QUERY_CASE_PLANE_PARALLEL 6    // closest: parallel to both planes, never a hit
#define MIXED_QUERY_CASE_PLANE_COPLANAR 7    // closest: inside the floor plane, never a hit
#define MIXED_QUERY_CASE_PLANE_BEHIND 8      // closest: the floor from below, back face
#define MIXED_QUERY_CASE_MIRRORED 9          // closest: through the masked hole to the mirrored ellipsoid
#define MIXED_QUERY_CASE_MASK_COVERED 10     // closest: the covered masked triangle in front of everything
#define MIXED_QUERY_CASE_MASK_HOLE 11        // closest: through the masked hole to the back plane
#define MIXED_QUERY_CASE_TIE_PLANE 12        // closest: plane and mesh at one distance; the plane's source is lower
#define MIXED_QUERY_CASE_TIE_MESH 13         // closest: plane and mesh at one distance; the mesh's source is lower
#define MIXED_QUERY_CASE_TIE_ANALYTIC 14     // closest: two coincident planes; the lower source, submitted second
#define MIXED_QUERY_CASE_TIE_EXCLUDED 15     // closest: TIE_PLANE with its winner excluded; the mesh behind it
#define MIXED_QUERY_CASE_SPAWN_INSIDE 16     // closest: SpawnInteractionRay from the sphere into itself
#define MIXED_QUERY_CASE_SPAWN_OUTSIDE 17    // closest: SpawnInteractionRay away from the sphere, never the sphere
#define MIXED_QUERY_CASE_CLEAR 18            // visibility: nothing on the segment
#define MIXED_QUERY_CASE_BLOCKED_ANALYTIC 19 // visibility: the sphere blocks
#define MIXED_QUERY_CASE_BLOCKED_MESH 20     // visibility: the covered masked triangle blocks
#define MIXED_QUERY_CASE_OPEN_HOLE 21        // visibility: a segment through the masked hole
#define MIXED_QUERY_CASE_SHADOW_OFFSCREEN 22 // TestInteractionVisibility: the off-screen sphere shadows the floor
#define MIXED_QUERY_CASE_LIT_BESIDE 23       // TestInteractionVisibility: the same light beside that shadow
#define MIXED_QUERY_CASE_SHADOW_FAR 24       // TestInteractionVisibility: a plane blocks far outside the scene bounds
#define MIXED_QUERY_CASE_RECORD_SPHERE 25    // a sphere record decodes to the same interaction
#define MIXED_QUERY_CASE_RECORD_PLANE 26     // a plane record decodes to the same interaction
#define MIXED_QUERY_CASE_RECORD_PAYLOAD 27   // a sphere record whose position is off the sphere
#define MIXED_QUERY_CASE_RECORD_KIND 28      // a sphere record that names a plane
#define MIXED_QUERY_CASE_ADAPTER 29          // the v1 adapter refuses an analytic interaction
#define MIXED_QUERY_CASE_V1_CLOSEST 30       // v1 TraceClosest refuses the mixed view
#define MIXED_QUERY_CASE_HALF 31             // closest: the half-plane on its covered side
#define MIXED_QUERY_CASE_HALF_BEHIND 32      // closest: the same point from behind, back face
#define MIXED_QUERY_CASE_HALF_PAST_EDGE 33   // closest: the same direction on the open side of the edge
#define MIXED_QUERY_CASE_HALF_BLOCKED 34     // visibility: the half-plane blocks
#define MIXED_QUERY_CASE_HALF_OPEN 35        // visibility: past its edge
#define MIXED_QUERY_CASE_RECORD_HALF 36      // a half-plane record decodes to the same interaction
#define MIXED_QUERY_CASE_COUNT 37

// In the Voxel configuration these slots probe a transformed grid at a chunk boundary.
#define MIXED_VOXEL_AXIS 0
#define MIXED_VOXEL_GRAZING 1
#define MIXED_VOXEL_EDGE 2
#define MIXED_VOXEL_CORNER 3
#define MIXED_VOXEL_REVERSE 4
#define MIXED_VOXEL_LEAF 5
#define MIXED_VOXEL_INSIDE 6
#define MIXED_VOXEL_CLEAR 7
#define MIXED_VOXEL_BLOCKED 8
#define MIXED_VOXEL_EXCLUDE 9
#define MIXED_VOXEL_CORRUPT 10

// In the Field configuration these slots probe bounded distance fields (issue 3686). mixed_query_scene.h places them:
//
// - room: crosses the floor plane and the covered masked triangle, with semi-extents 0.6, 0.4 and 1 around
//   (-2, -2, 0.5).
// - shade: radius 1.5 around (6, -20, 6), behind every camera, between the directional light and (6, 0, 0).
// - exhausted: below the floor around (0, -6, -5), with a budget of two steps.
// - sheet: below the floor in y = -6 around x = 4, without thickness.
//
// Fields below the floor never meet a path sample.
#define MIXED_FIELD_OUTSIDE 0               // closest and record: the room field, before the mesh it crosses
#define MIXED_FIELD_BESIDE 1                // closest: just past the field's tangent face, the mesh behind it
#define MIXED_FIELD_GRAZING 2               // closest: just inside that face
#define MIXED_FIELD_CORNER 3                // closest: a rounded corner under uneven scale
#define MIXED_FIELD_INSIDE 4                // closest: from inside the field, back face
#define MIXED_FIELD_FLOOR 5                 // closest: the floor beside the field that crosses it
#define MIXED_FIELD_EXCLUDED 6              // closest: OUTSIDE with the field excluded; the mesh inside it
#define MIXED_FIELD_SPAWN_OUTSIDE 7         // closest: SpawnInteractionRay away from the field, never the field
#define MIXED_FIELD_CORRUPT 8               // a field record whose position is off the surface
#define MIXED_FIELD_EXHAUSTED 9             // closest: the budget runs out in front of the back plane
#define MIXED_FIELD_EXHAUSTED_VISIBILITY 10 // visibility: nothing else on the segment
#define MIXED_FIELD_EXHAUSTED_BLOCKED 11    // visibility: the back plane blocks whatever the march would find
#define MIXED_FIELD_SHEET 12                // closest: a hit without a normal
#define MIXED_FIELD_SHEET_VISIBILITY 13     // visibility: the sheet still blocks
#define MIXED_FIELD_SHADOW_OFFSCREEN 14     // TestInteractionVisibility: the shade field shadows the floor
#define MIXED_FIELD_LIT 15                  // TestInteractionVisibility: the same light where no field is
#define MIXED_FIELD_COUNT 16

// MixedQueryCaseRecord.Diagnostics.y when the case latched no failure.
#define MIXED_QUERY_NO_FAILURE 0xffffffffU

// Source identities of the World instances.
#define MIXED_QUERY_SOURCE_TIE_LOW 29
#define MIXED_QUERY_SOURCE_FLOOR 30
#define MIXED_QUERY_SOURCE_BACK 31
#define MIXED_QUERY_SOURCE_SPHERE 32
#define MIXED_QUERY_SOURCE_ELLIPSOID 33
#define MIXED_QUERY_SOURCE_OCCLUDER 34
#define MIXED_QUERY_SOURCE_MASK 35
#define MIXED_QUERY_SOURCE_TIE_HIGH 36
#define MIXED_QUERY_SOURCE_LAMP 37
#define MIXED_QUERY_SOURCE_FLOOR_COPY 38
#define MIXED_QUERY_SOURCE_HALF 40
#define MIXED_QUERY_SOURCE_FIELD_ROOM 41
#define MIXED_QUERY_SOURCE_FIELD_SHADE 42
#define MIXED_QUERY_SOURCE_FIELD_EXHAUSTED 43
#define MIXED_QUERY_SOURCE_FIELD_SHEET 44

// Path samples: one work item per camera ray of a GRID_X by GRID_Y grid.
#define MIXED_PATH_GRID_X 64
#define MIXED_PATH_GRID_Y 48
#define MIXED_PATH_COUNT 3072
#define MIXED_PATH_VERTICES 4
// Random dimensions of a path: two for the pixel, then per vertex the light choice, three for the light's shape and
// three for the continuation.
#define MIXED_PATH_CAMERA_DIMENSIONS 2
#define MIXED_PATH_LIGHT_SHAPE_OFFSET 1
#define MIXED_PATH_CONTINUATION_OFFSET 4
#define MIXED_PATH_VERTEX_DIMENSIONS 7
// Camera of the path samples, in metres: a pinhole at (0, CAMERA_Y, CAMERA_Z) looking along +Y with these half extents
// of its image plane at unit distance.
#define MIXED_PATH_CAMERA_Y (-7.0)
#define MIXED_PATH_CAMERA_Z 2.0
#define MIXED_PATH_HALF_WIDTH 0.8
#define MIXED_PATH_HALF_HEIGHT 0.6
// Maximum distance of a path segment in metres.
#define MIXED_PATH_MAXIMUM_DISTANCE 1000.0
// MixedPathRecord.Vertices word of a vertex: primitive kind in the high bits, representation-local index below.
#define MIXED_PATH_KIND_SHIFT 28
