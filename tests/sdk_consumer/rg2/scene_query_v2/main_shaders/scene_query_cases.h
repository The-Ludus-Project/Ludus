#pragma once
// Cases of the scene query v2 parity fixture, shared by its Slang program (scene_query_cases.slang) and the C++
// parity test (render_graph_scene_query_tests.cpp). Every ray points along -Z from SCENE_QUERY_RAY_TOP_Z.
//
// Scene, all instances with identity transforms:
//   wall   z = -2, x and y in [-4, 4], two triangles, source SCENE_QUERY_WALL_SOURCE
//   masked z = -1, an alpha-masked mesh: a covered triangle around (-2, 0) and a hole triangle (vertex alpha
//          zero) around (2, 0), source SCENE_QUERY_MASKED_SOURCE
//   tie    z = -0.5 around (0, 3): one mesh drawn by two coincident instances; the higher source is packed first

#define SCENE_QUERY_CASE_MASK_COVERED 0          // closest: the masked mesh's covered triangle
#define SCENE_QUERY_CASE_MASK_HOLE 1             // closest: through the masked hole to the wall
#define SCENE_QUERY_CASE_TIE 2                   // closest: coincident instances; the lower stable source wins
#define SCENE_QUERY_CASE_TIE_EXCLUDED 3          // closest: the tie winner excluded; the other instance at one distance
#define SCENE_QUERY_CASE_MISS 4                  // closest: outside every primitive
#define SCENE_QUERY_CASE_INTERVAL_INCLUSIVE 5    // closest: the far bound equals the hit distance
#define SCENE_QUERY_CASE_INTERVAL_BELOW 6        // closest: the far bound one ulp below the hit distance
#define SCENE_QUERY_CASE_INTERVAL_MINIMUM 7      // closest: the near bound past the masked triangle
#define SCENE_QUERY_CASE_SELF 8                  // closest: origin on the covered triangle, near bound zero
#define SCENE_QUERY_CASE_SELF_EXCLUDED 9         // closest: the same with the covered triangle excluded
#define SCENE_QUERY_CASE_SPAWN 10                // closest: SpawnInteractionRay leaves the covered triangle
#define SCENE_QUERY_CASE_VISIBILITY_CLEAR 11     // visibility: the segment ends before the covered triangle
#define SCENE_QUERY_CASE_VISIBILITY_BLOCKED 12   // visibility: the closed far bound lies on the covered triangle
#define SCENE_QUERY_CASE_VISIBILITY_HOLE 13      // visibility: through the masked hole
#define SCENE_QUERY_CASE_VISIBILITY_EXCLUDED 14  // visibility: the blocker excluded
#define SCENE_QUERY_CASE_INTERACTION_VISIBLE 15  // TestInteractionVisibility from the wall through the hole
#define SCENE_QUERY_CASE_INTERACTION_BLOCKED 16  // TestInteractionVisibility from the covered triangle past the wall
#define SCENE_QUERY_CASE_SURFACE_BUDGET 17       // one closest query more than the surface budget
#define SCENE_QUERY_CASE_VISIBILITY_BUDGET 18    // one visibility query more than the visibility budget
#define SCENE_QUERY_CASE_RECORD_ROUND_TRIP 19    // a covered-triangle record decodes to the same interaction
#define SCENE_QUERY_CASE_RECORD_MISS 20          // a miss record decodes as a miss
#define SCENE_QUERY_CASE_RECORD_GENERATION 21    // another generation
#define SCENE_QUERY_CASE_RECORD_SAMPLE 22        // another sample
#define SCENE_QUERY_CASE_RECORD_SLOT 23          // another slot
#define SCENE_QUERY_CASE_RECORD_ZERO 24          // never written
#define SCENE_QUERY_CASE_RECORD_CODEC 25         // an unknown codec tag
#define SCENE_QUERY_CASE_RECORD_PAYLOAD_COUNT 26 // a payload count the codec does not use
#define SCENE_QUERY_CASE_RECORD_PAYLOAD_WORD 27  // a nonzero unused payload word
#define SCENE_QUERY_CASE_RECORD_BARYCENTRIC 28   // a barycentric outside the triangle
#define SCENE_QUERY_CASE_RECORD_RESERVED 29      // a reserved header bit
#define SCENE_QUERY_CASE_RECORD_PRIMITIVE 30     // a primitive index outside the scene
#define SCENE_QUERY_CASE_RECORD_INSTANCE 31      // an instance that does not own the primitive
#define SCENE_QUERY_CASE_RECORD_FAILURE 32       // a stored failure
#define SCENE_QUERY_CASE_STALE_EXCLUSION 33      // an exclusion from another generation
#define SCENE_QUERY_CASE_UNKNOWN_EXCLUSION 34    // an exclusion with an unknown representation tag
#define SCENE_QUERY_CASE_STALE_INTERACTION 35    // SpawnInteractionRay from another generation's interaction
#define SCENE_QUERY_CASE_ADAPTER 36              // TryGetSurfaceHit, material and emission agree with v1
#define SCENE_QUERY_CASE_ADAPTER_UNKNOWN 37      // the v1 adapter refuses a non-triangle primitive
#define SCENE_QUERY_CASE_V1_MIXED_CLOSEST 38     // v1 TraceClosest on a mixed view
#define SCENE_QUERY_CASE_V1_MIXED_VISIBILITY 39  // v1 TestVisibility on a mixed view
#define SCENE_QUERY_CASE_V2_UNKNOWN_VIEW 40      // v2 on a view with a representation no provider serves
#define SCENE_QUERY_CASE_EMPTY_VIEW 41           // v2 on a view that admits no representation
#define SCENE_QUERY_CASE_V1_TIE 42               // v1 TraceClosest keeps its own tie rule
#define SCENE_QUERY_CASE_ENCODE_KIND 43          // an unknown representation with a valid triangle codec
#define SCENE_QUERY_CASE_ENCODE_CODEC 44         // an unknown codec whose low bits name the triangle codec
#define SCENE_QUERY_CASE_ENCODE_PAYLOAD 45       // nonzero unused words before encoding
#define SCENE_QUERY_CASE_ENCODE_GENERATION 46    // a stale primitive supplied to the writer
#define SCENE_QUERY_CASE_ENCODE_DISTANCE 47      // negative distance supplied to the writer
#define SCENE_QUERY_CASE_ENCODE_VIEW 48          // unknown view bit beyond the header field
#define SCENE_QUERY_CASE_RECORD_EMPTY_VIEW 49    // a triangle record claiming an empty view
#define SCENE_QUERY_CASE_COUNT 50

// SceneQueryCaseRecord.Diagnostics.y when the case latched no failure.
#define SCENE_QUERY_NO_FAILURE 0xffffffffU
// SceneQueryCaseRecord.Extra.x bits.
#define SCENE_QUERY_FLAG_ROUND_TRIP_EQUAL 1U // the decoded interaction equals the encoded one
#define SCENE_QUERY_FLAG_ADAPTER_TRIANGLE 2U // TryGetSurfaceHit names the interaction's triangle
#define SCENE_QUERY_FLAG_ADAPTER_MATERIAL 4U // EvaluateInteractionMaterial equals EvaluateMaterial
#define SCENE_QUERY_FLAG_ADAPTER_EMISSION 8U // EvaluateInteractionEmission equals EvaluateEmission
#define SCENE_QUERY_FLAG_TRIANGLE_ACCESS 16U // TryGetInteractionTriangle returns the payload barycentrics

// Ray columns (x, y) and the top of every ray.
#define SCENE_QUERY_RAY_TOP_Z 1
#define SCENE_QUERY_COVERED_X (-2)
#define SCENE_QUERY_HOLE_X 2
#define SCENE_QUERY_TIE_Y 3
#define SCENE_QUERY_MISS_X 6
// Plane heights.
#define SCENE_QUERY_WALL_Z (-2)
#define SCENE_QUERY_MASKED_Z (-1)
// Source identities.
#define SCENE_QUERY_WALL_SOURCE 10
#define SCENE_QUERY_MASKED_SOURCE 11
#define SCENE_QUERY_TIE_LOW_SOURCE 12
#define SCENE_QUERY_TIE_HIGH_SOURCE 13
// Interval values in metres: the near bound past the masked triangle, segment lengths and the far light offsets.
#define SCENE_QUERY_PAST_MASK_DISTANCE 2.5
#define SCENE_QUERY_CLEAR_LENGTH 1.5
#define SCENE_QUERY_SPAWN_LENGTH 10
#define SCENE_QUERY_LIGHT_ABOVE_Z 5
#define SCENE_QUERY_LIGHT_BELOW_Z (-5)
// The unknown representation tag and view bit the rejection cases use.
#define SCENE_QUERY_UNKNOWN_KIND 9U
#define SCENE_QUERY_UNKNOWN_VIEW_BIT 2U
#define SCENE_QUERY_UNKNOWN_CODEC 7U
