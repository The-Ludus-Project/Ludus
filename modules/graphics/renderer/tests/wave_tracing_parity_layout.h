#pragma once
// Shared scalar-wave parity buffer schema. Three uint4 header records followed by Resolution^2 float-bit masks.
// Header 0: wavelength, SigmaX, SigmaY, half width. Header 1: half height, resolution (uint), receiver x/y.
// Header 2: receiver z, initial rho, propagation distance, reserved. Results: field xy, power, phase admission;
// then variances xy and covariances xy. All physical inputs use metres and square metres.
#define LUDUS_WAVE_PARITY_CASE_COUNT 16
#define LUDUS_WAVE_PARITY_RESOLUTION 32
#define LUDUS_WAVE_PARITY_HEADER_RECORDS 3
#define LUDUS_WAVE_PARITY_COMPONENTS 4
#define LUDUS_WAVE_PARITY_CASE_RECORDS                                                                                 \
    (LUDUS_WAVE_PARITY_HEADER_RECORDS +                                                                                \
     LUDUS_WAVE_PARITY_RESOLUTION * LUDUS_WAVE_PARITY_RESOLUTION / LUDUS_WAVE_PARITY_COMPONENTS)
#define LUDUS_WAVE_PARITY_RESULT_RECORDS 3

// Cone mode: origin/radius, direction/slope, axis/tag, aspect/near/far/reserved, three triangle vertices.
#define LUDUS_WAVE_PARITY_CONE_TAG 0x434f4e45

#define LUDUS_WAVE_PARITY_REGION_TAG 0x5245474e
#define LUDUS_WAVE_PARITY_REGION_CONE_FIRST 4
#define LUDUS_WAVE_PARITY_REGION_CONE_RECORDS 4
#define LUDUS_WAVE_PARITY_REGION_HASH_FACTOR 1664525

#define LUDUS_WAVE_PARITY_CONNECTION_TAG 0x434f4e4e
// UTD connection mode: the region cone records carry source, unit direction, distance and wavelength.
#define LUDUS_WAVE_PARITY_UTD_CONNECTION_TAG 0x55544443
// Fraunhofer connection mode: the same records as the UTD mode.
#define LUDUS_WAVE_PARITY_FRAUNHOFER_CONNECTION_TAG 0x46524e43
// UTD edge-field mode (EvaluateUtdIncidentEdgeField on one synthetic edge, issue #1612): record 0 holds face 1's
// in-face direction (xyz), record 1 the edge's begin (xyz) and face count (w), record 2 its end (xyz) and wavelength
// (w), record 3 face 0's direction (xyz) and a nonzero word for a plane wave (w). Each case's first record holds the
// point source or the unit propagation direction (xyz), its second the receiver (xyz) and a nonzero word when the
// direct connection is visible (w). Results: field xy, IsDiffracting and the ready status; then the WaveConnectionField
// of the same connection with the edge rebuilt by TryMakeUtdEdge from triangle corners (field xy, power, edge count,
// or all zero when TryMakeUtdEdge fails); then EvaluateWaveFreeSpaceField from the point source (field xy; zero for a
// plane wave). Each face's opposite corner lies UTD_EDGE_OPPOSITE_ALONG of the way along the
// edge, UTD_EDGE_OPPOSITE_OFFSET metres along that face's in-face direction.
#define LUDUS_WAVE_PARITY_UTD_EDGE_TAG 0x55544445
#define LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_ALONG 0.25
#define LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_OFFSET 0.5
// Relayed chain mode: record 2 holds wavelength, operator, leg count and reflection mask; each case's four records
// hold the chain's vertices (xyz) and each leg's refractive index (w), light first.
#define LUDUS_WAVE_PARITY_CHAIN_TAG 0x43484e43
#define LUDUS_WAVE_PARITY_CHAIN_RECORD 2
// Distant connection mode: record 2 holds wavelength, operator, a nonzero word for a relay through one mirror event and
// zero; each case's first record holds the receiver (xyz), its second the unit direction towards the light (xyz) and
// its third the mirror event (xyz). The GPU builds the chain from the light's virtual source plane.
#define LUDUS_WAVE_PARITY_DISTANT_TAG 0x44535443
// Spectral camera mode (spectral_sensor.slang): record 1 + i holds case i's wavelength in nanometres and a linear RGB
// triple whose red channel is also a wavelength draw in [0, 1). Results: sensitivity xyz and the uplifted value, then
// the CIE 1931 xyz and the sampled wavelength, then ScaleWaveWavelengthWorld of the design wavelength
// SPECTRUM_DESIGN_WAVELENGTH_WORLD at the case's wavelength.
#define LUDUS_WAVE_PARITY_SPECTRUM_TAG 0x53504543
#define LUDUS_WAVE_PARITY_SPECTRUM_DESIGN_WAVELENGTH_WORLD 0.005
