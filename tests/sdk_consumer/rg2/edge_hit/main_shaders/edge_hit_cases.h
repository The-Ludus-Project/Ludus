#pragma once
// Cases of the checked edge construction fixture (issue 3941), shared by its Slang program (edge_hit_cases.slang), the
// CPU twin tests (scene_edge_hit_tests.cpp) and the GPU parity test (render_graph_edge_hit_tests.cpp). Every case names
// its seed triangle by three world corners and an ordinal among the packed triangles with those corners, so the shader
// and the C++ tests find the same packed index without sharing the packing order.
//
// Scene, all in world metres (one mesh per block; corners A and B are the tested edge, C and D the two opposite
// corners):
//   wedge        A (-1, 0, 0), B (1, 0, 0), C (0, 1, 0), D (0, 0, 1): faces ABC and BAD at a right angle, drawn by two
//                coincident instances
//   flat         the wedge moved by EDGE_HIT_FLAT_OFFSET_Y with D at (0, -1, 0): coplanar faces
//   fin          moved by EDGE_HIT_FIN_OFFSET_Y with D at (0, 2, 0): both faces on one side
//   duplicate    moved by EDGE_HIT_DUPLICATE_OFFSET_Y: ABC twice, once as BAC
//   nonmanifold  moved by EDGE_HIT_NONMANIFOLD_OFFSET_Y: ABC, BAD and ABE with E (0, 0, -1)
//   masked       moved by EDGE_HIT_MASKED_OFFSET_Y: the wedge with an alpha-masked material
//   far          the wedge moved by EDGE_HIT_FAR_OFFSET_X: binary32 spacing near 1 km

#define EDGE_HIT_CASE_INTERIOR 0       // wedge, point inside the edge: Ready with two faces
#define EDGE_HIT_CASE_REVERSED 1       // the same with the corners swapped: Ready, same faces
#define EDGE_HIT_CASE_OTHER_SEED 2     // the same edge seeded from face BAD: Ready, same faces
#define EDGE_HIT_CASE_KNIFE 3          // edge BC of the wedge, which only ABC owns: Ready with one face
#define EDGE_HIT_CASE_COINCIDENT 4     // the coincident instance's ABC: Ready with that instance's faces
#define EDGE_HIT_CASE_NEAR_LINE 5      // a point off the line by less than its error bound: Ready
#define EDGE_HIT_CASE_OFF_LINE 6       // a point clearly off the line: Invalid
#define EDGE_HIT_CASE_NEAR_OFF_LINE 7  // a point off the line by more than its error bound: Invalid
#define EDGE_HIT_CASE_AT_BEGIN 8       // the point is corner A: Unsupported (corner diffraction)
#define EDGE_HIT_CASE_NEAR_BEGIN 9     // inside the edge, within the error bound of A: Unsupported
#define EDGE_HIT_CASE_NEAR_END 10      // past B, within the error bound of B: Unsupported
#define EDGE_HIT_CASE_PAST_END 11      // clearly past B: Invalid
#define EDGE_HIT_CASE_BEFORE_BEGIN 12  // clearly before A: Invalid
#define EDGE_HIT_CASE_NAN_POINT 13     // a NaN point: Invalid
#define EDGE_HIT_CASE_BAD_TRIANGLE 14  // the triangle count as the seed index: Invalid
#define EDGE_HIT_CASE_BAD_CORNER 15    // end corner 3: Invalid
#define EDGE_HIT_CASE_SAME_CORNER 16   // begin and end corners equal: Invalid
#define EDGE_HIT_CASE_CAPACITY 17      // a one-entry traversal stack below an interior root: Capacity
#define EDGE_HIT_CASE_ZERO_CAPACITY 18 // a zero traversal stack capacity: Invalid
#define EDGE_HIT_CASE_FLAT 19          // coplanar faces: Unsupported
#define EDGE_HIT_CASE_FIN 20           // a zero-angle fin: Unsupported
#define EDGE_HIT_CASE_DUPLICATE 21     // a repeated face: Unsupported
#define EDGE_HIT_CASE_NONMANIFOLD 22   // three faces: Unsupported
#define EDGE_HIT_CASE_MASKED 23        // alpha-masked faces: Unsupported
#define EDGE_HIT_CASE_FAR 24           // the far wedge, point inside the edge: Ready with a larger error bound
#define EDGE_HIT_CASE_FAR_NEAR_LINE 25 // the far wedge, NEAR_OFF_LINE's offset: Ready under the larger bound
#define EDGE_HIT_CASE_UTD_POINT 26     // the PointWorld of a diffracting EvaluateUtdEdgeField on the wedge: Ready
#define EDGE_HIT_CASE_DEFAULT_STACK 27 // INTERIOR through MakeEdgeHit, the default-stack entry point: Ready
#define EDGE_HIT_CASE_COUNT 28

// EdgeHitCaseRecord.Point.w bits.
#define EDGE_HIT_FLAG_POINT_UNCHANGED 1U  // a Ready result's PositionWorld equals the requested point bit for bit
#define EDGE_HIT_FLAG_CURRENT 2U          // IsEdgeHitCurrent accepts the result
#define EDGE_HIT_FLAG_STALE_GENERATION 4U // IsEdgeHitCurrent accepts the result with another generation
#define EDGE_HIT_FLAG_FORGED_INSTANCE 8U  // IsEdgeHitCurrent accepts the result with another instance
#define EDGE_HIT_FLAG_FORGED_TRIANGLE 16U // IsEdgeHitCurrent accepts the result with a face of another edge
#define EDGE_HIT_FLAG_OUTPUT_CLEARED 32U  // a failed result is the cleared EdgeHit
#define EDGE_HIT_FLAG_UTD_DIFFRACTING 64U // EvaluateUtdEdgeField diffracts the UTD_POINT case's pair
// Request.x of a case whose seed corners name no packed triangle.
#define EDGE_HIT_NO_SEED 0xffffffffU
// The most packed triangles the fixture scans when it finds a seed or counts the scene.
#define EDGE_HIT_TRIANGLE_SCAN_LIMIT 64

// Wedge corners in metres.
#define EDGE_HIT_EDGE_HALF_LENGTH 1
#define EDGE_HIT_OPPOSITE_DISTANCE 1
// Mesh offsets in metres.
#define EDGE_HIT_FLAT_OFFSET_Y 4
#define EDGE_HIT_FIN_OFFSET_Y 8
#define EDGE_HIT_DUPLICATE_OFFSET_Y 12
#define EDGE_HIT_NONMANIFOLD_OFFSET_Y 16
#define EDGE_HIT_MASKED_OFFSET_Y 20
#define EDGE_HIT_FAR_OFFSET_X 1000
// Fin's second opposite corner, further along +Y than C.
#define EDGE_HIT_FIN_SECOND_Y 2
// Points along the edge, as x in metres from the edge's middle.
#define EDGE_HIT_INTERIOR_X 0.25
#define EDGE_HIT_NEAR_BEGIN_X (-0.999999)
#define EDGE_HIT_NEAR_END_X 1.000001
#define EDGE_HIT_PAST_END_X 1.5
#define EDGE_HIT_BEFORE_BEGIN_X (-1.5)
// Offsets across the edge in metres: inside and outside a unit edge's bound (about 3e-6 m) and clearly off.
#define EDGE_HIT_NEAR_LINE_OFFSET 1e-7
#define EDGE_HIT_NEAR_OFF_LINE_OFFSET 1e-5
#define EDGE_HIT_OFF_LINE_OFFSET 0.01
// UTD_POINT's source and receiver in world metres, both outside the wedge's right-angle interior (y > 0 and z > 0),
// and its wavelength.
#define EDGE_HIT_UTD_SOURCE_X 0.2
#define EDGE_HIT_UTD_SOURCE_Y (-1)
#define EDGE_HIT_UTD_SOURCE_Z 0.5
#define EDGE_HIT_UTD_RECEIVER_X 0.4
#define EDGE_HIT_UTD_RECEIVER_Y 0.5
#define EDGE_HIT_UTD_RECEIVER_Z (-1)
#define EDGE_HIT_UTD_WAVELENGTH 0.001
// Source identities of the items.
#define EDGE_HIT_WEDGE_SOURCE 30
#define EDGE_HIT_WEDGE_TWIN_SOURCE 31
#define EDGE_HIT_FLAT_SOURCE 32
#define EDGE_HIT_FIN_SOURCE 33
#define EDGE_HIT_DUPLICATE_SOURCE 34
#define EDGE_HIT_NONMANIFOLD_SOURCE 35
#define EDGE_HIT_MASKED_SOURCE 36
#define EDGE_HIT_FAR_SOURCE 37
